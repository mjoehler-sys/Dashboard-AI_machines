#include "poller.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ssh.h"
#include "util.h"

static int load_script(Poller *poller) {
    const char *path = getenv("DASHBOARD_SCRIPT");
    if (path == NULL) {
        path = "scripts/host_metrics.sh";
    }
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "Metrik-Skript nicht gefunden: %s\n", path);
        return -1;
    }
    size_t read_bytes = fread(poller->script, 1, sizeof(poller->script) - 1, file);
    fclose(file);
    poller->script[read_bytes] = '\0';
    return read_bytes > 0 ? 0 : -1;
}

static void state_init(HostState *state, Poller *poller, const HostConfig *config) {
    memset(state, 0, sizeof(*state));
    state->config = *config;
    state->owner = poller;
    pthread_mutex_init(&state->lock, NULL);
    snprintf(state->status, sizeof(state->status), "unknown");
    state->ping_ms = UNKNOWN_VALUE;
    state->history_size = poller->settings->history_size;
    state->cpu_history = calloc((size_t)state->history_size, sizeof(double));
    state->mem_history = calloc((size_t)state->history_size, sizeof(double));
    atomic_init(&state->stop, 0);
    metrics_init(&state->metrics);
    state->initialized = 1;
    state->used = 1;
}

static void state_destroy(HostState *state) {
    atomic_store(&state->stop, 1);
    if (state->thread_started) {
        pthread_join(state->thread, NULL);
        state->thread_started = 0;
    }
    free(state->cpu_history);
    free(state->mem_history);
    state->cpu_history = NULL;
    state->mem_history = NULL;
    pthread_mutex_destroy(&state->lock);
    state->initialized = 0;
    state->used = 0;
}

int poller_init(Poller *poller, Settings *settings, const char *config_path) {
    memset(poller, 0, sizeof(*poller));
    poller->settings = settings;
    atomic_init(&poller->stop, 0);
    pthread_mutex_init(&poller->hosts_lock, NULL);
    snprintf(poller->config_path, sizeof(poller->config_path), "%s", config_path);
    if (load_script(poller) != 0) {
        return -1;
    }
    for (int i = 0; i < settings->host_count; i++) {
        state_init(&poller->states[i], poller, &settings->hosts[i]);
        if (poller->states[i].cpu_history == NULL || poller->states[i].mem_history == NULL) {
            return -1;
        }
    }
    poller->state_count = settings->host_count;
    return 0;
}

static void set_offline(HostState *state, const char *error) {
    pthread_mutex_lock(&state->lock);
    snprintf(state->status, sizeof(state->status), "offline");
    snprintf(state->error, sizeof(state->error), "%s", error);
    pthread_mutex_unlock(&state->lock);
}

static void set_ping(HostState *state, double ping_ms) {
    pthread_mutex_lock(&state->lock);
    state->ping_ms = ping_ms;
    pthread_mutex_unlock(&state->lock);
}

static void history_push(HostState *state, double cpu, double mem) {
    state->cpu_history[state->history_index] = cpu;
    state->mem_history[state->history_index] = mem;
    state->history_index = (state->history_index + 1) % state->history_size;
    if (state->history_count < state->history_size) {
        state->history_count++;
    }
}

static void poll_once(Poller *poller, HostState *state) {
    char error[256] = {0};
    double ping_ms = UNKNOWN_VALUE;
    if (ssh_ping(&state->config, poller->settings, &ping_ms, error, sizeof(error)) != 0) {
        set_ping(state, UNKNOWN_VALUE);
        set_offline(state, error);
        return;
    }
    char output[16384];
    if (ssh_run_metrics(&state->config, poller->settings, poller->script,
                        output, sizeof(output), error, sizeof(error)) != 0) {
        set_ping(state, ping_ms);
        set_offline(state, error);
        return;
    }
    HostMetrics metrics;
    if (parse_metrics(output, &metrics) != 0) {
        set_ping(state, ping_ms);
        set_offline(state, "Metriken des Rechners waren unverständlich");
        return;
    }
    double now = monotonic_seconds();
    pthread_mutex_lock(&state->lock);
    state->ping_ms = ping_ms;
    metrics.cpu_percent = cpu_percent(&state->previous_cpu, &metrics.cpu);
    metrics.mem_percent = mem_percent(metrics.mem_total_kb, metrics.mem_available_kb);
    double interval = state->previous_net_time > 0.0
                          ? now - state->previous_net_time
                          : UNKNOWN_VALUE;
    compute_net_rates(metrics.net, metrics.net_count,
                      state->previous_net, state->previous_net_count, interval);
    state->previous_cpu = metrics.cpu;
    memcpy(state->previous_net, metrics.net, sizeof(state->previous_net));
    state->previous_net_count = metrics.net_count;
    state->previous_net_time = now;
    if (metrics.cpu_percent >= 0.0 || metrics.mem_percent >= 0.0) {
        history_push(state, metrics.cpu_percent, metrics.mem_percent);
    }
    state->metrics = metrics;
    state->has_metrics = 1;
    snprintf(state->status, sizeof(state->status), "online");
    state->error[0] = '\0';
    pthread_mutex_unlock(&state->lock);
}

static void *poll_loop(void *argument) {
    HostState *state = argument;
    Poller *poller = state->owner;
    while (!atomic_load(&poller->stop) && !atomic_load(&state->stop)) {
        poll_once(poller, state);
        for (int i = 0; i < poller->settings->poll_interval * 10; i++) {
            if (atomic_load(&poller->stop) || atomic_load(&state->stop)) {
                return NULL;
            }
            usleep(100000);
        }
    }
    return NULL;
}

int poller_start(Poller *poller) {
    atomic_store(&poller->stop, 0);
    pthread_mutex_lock(&poller->hosts_lock);
    for (int i = 0; i < poller->state_count; i++) {
        HostState *state = &poller->states[i];
        if (state->used && !state->thread_started) {
            atomic_store(&state->stop, 0);
            if (pthread_create(&state->thread, NULL, poll_loop, state) == 0) {
                state->thread_started = 1;
            }
        }
    }
    pthread_mutex_unlock(&poller->hosts_lock);
    return 0;
}

void poller_stop(Poller *poller) {
    atomic_store(&poller->stop, 1);
    for (int i = 0; i < poller->state_count; i++) {
        HostState *state = &poller->states[i];
        if (state->initialized) {
            state_destroy(state);
        }
    }
    pthread_mutex_destroy(&poller->hosts_lock);
}

int poller_add_host(Poller *poller, const HostConfig *config,
                    char *error, size_t error_size) {
    pthread_mutex_lock(&poller->hosts_lock);
    for (int i = 0; i < poller->settings->host_count; i++) {
        if (strcmp(poller->settings->hosts[i].id, config->id) == 0) {
            snprintf(error, error_size, "Die ID '%s' ist bereits vergeben", config->id);
            pthread_mutex_unlock(&poller->hosts_lock);
            return 1;
        }
    }
    if (poller->settings->host_count >= MAX_HOSTS) {
        snprintf(error, error_size, "Maximale Anzahl von %d Rechnern erreicht", MAX_HOSTS);
        pthread_mutex_unlock(&poller->hosts_lock);
        return 2;
    }
    int slot = -1;
    for (int i = 0; i < poller->state_count; i++) {
        if (!poller->states[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (poller->state_count >= MAX_HOSTS) {
            snprintf(error, error_size, "Maximale Anzahl von %d Rechnern erreicht", MAX_HOSTS);
            pthread_mutex_unlock(&poller->hosts_lock);
            return 2;
        }
        slot = poller->state_count++;
    }
    HostState *state = &poller->states[slot];
    if (state->initialized) {
        snprintf(error, error_size, "Interner Fehler beim Anlegen des Rechners");
        pthread_mutex_unlock(&poller->hosts_lock);
        return -1;
    }
    state_init(state, poller, config);
    if (state->cpu_history == NULL || state->mem_history == NULL) {
        state_destroy(state);
        snprintf(error, error_size, "Speicher konnte nicht reserviert werden");
        pthread_mutex_unlock(&poller->hosts_lock);
        return -1;
    }
    poller->settings->hosts[poller->settings->host_count++] = *config;
    if (pthread_create(&state->thread, NULL, poll_loop, state) == 0) {
        state->thread_started = 1;
        pthread_mutex_unlock(&poller->hosts_lock);
        return 0;
    }
    poller->settings->host_count--;
    state_destroy(state);
    snprintf(error, error_size, "Überwachungs-Thread konnte nicht gestartet werden");
    pthread_mutex_unlock(&poller->hosts_lock);
    return -1;
}

int poller_remove_host(Poller *poller, const char *host_id,
                       char *error, size_t error_size) {
    pthread_mutex_lock(&poller->hosts_lock);
    int slot = -1;
    for (int i = 0; i < poller->state_count; i++) {
        if (poller->states[i].used &&
            strcmp(poller->states[i].config.id, host_id) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        snprintf(error, error_size, "Host '%s' nicht gefunden", host_id);
        pthread_mutex_unlock(&poller->hosts_lock);
        return 1;
    }
    HostState *state = &poller->states[slot];
    state->used = 0;
    atomic_store(&state->stop, 1);
    for (int i = 0; i < poller->settings->host_count; i++) {
        if (strcmp(poller->settings->hosts[i].id, host_id) == 0) {
            memmove(&poller->settings->hosts[i], &poller->settings->hosts[i + 1],
                    (size_t)(poller->settings->host_count - i - 1) * sizeof(HostConfig));
            poller->settings->host_count--;
            break;
        }
    }
    pthread_mutex_unlock(&poller->hosts_lock);
    state_destroy(state);
    return 0;
}

int poller_save_config(Poller *poller) {
    pthread_mutex_lock(&poller->hosts_lock);
    int result = save_settings(poller->config_path, poller->settings);
    pthread_mutex_unlock(&poller->hosts_lock);
    return result;
}

static cJSON *number_or_null(double value) {
    if (value < 0.0) {
        return cJSON_CreateNull();
    }
    return cJSON_CreateNumber(value);
}

static cJSON *host_to_json(HostState *state) {
    pthread_mutex_lock(&state->lock);
    cJSON *host = cJSON_CreateObject();
    cJSON_AddStringToObject(host, "id", state->config.id);
    cJSON_AddStringToObject(host, "name", state->config.name);
    cJSON_AddStringToObject(host, "host", state->config.address);
    cJSON_AddNumberToObject(host, "port", state->config.port);
    cJSON_AddStringToObject(host, "status", state->status);
    cJSON_AddItemToObject(host, "ping_ms", number_or_null(state->ping_ms));
    if (state->error[0] != '\0') {
        cJSON_AddStringToObject(host, "error", state->error);
    } else {
        cJSON_AddNullToObject(host, "error");
    }
    cJSON *metrics = cJSON_CreateObject();
    if (state->has_metrics) {
        HostMetrics *m = &state->metrics;
        cJSON_AddStringToObject(metrics, "hostname", m->hostname);
        cJSON_AddStringToObject(metrics, "os", m->os);
        cJSON_AddStringToObject(metrics, "cpu_model", m->cpu_model);
        cJSON_AddItemToObject(metrics, "uptime_seconds", number_or_null(m->uptime_seconds));
        cJSON_AddItemToObject(metrics, "load1", number_or_null(m->load1));
        cJSON_AddItemToObject(metrics, "load5", number_or_null(m->load5));
        cJSON_AddItemToObject(metrics, "load15", number_or_null(m->load15));
        cJSON_AddItemToObject(metrics, "cpu_percent", number_or_null(m->cpu_percent));
        cJSON_AddItemToObject(metrics, "mem_percent", number_or_null(m->mem_percent));
        cJSON_AddItemToObject(metrics, "mem_total_kb", number_or_null(m->mem_total_kb));
        cJSON_AddItemToObject(metrics, "mem_available_kb", number_or_null(m->mem_available_kb));
        cJSON_AddItemToObject(metrics, "disk_use_percent", number_or_null(m->disk_use_percent));
        cJSON_AddItemToObject(metrics, "disk_total_kb", number_or_null(m->disk_total_kb));
        cJSON_AddItemToObject(metrics, "disk_used_kb", number_or_null(m->disk_used_kb));
        cJSON *net = cJSON_CreateArray();
        for (int i = 0; i < m->net_count; i++) {
            cJSON *entry = cJSON_CreateObject();
            cJSON_AddStringToObject(entry, "interface", m->net[i].interface);
            cJSON_AddNumberToObject(entry, "rx_bytes", (double)m->net[i].rx_bytes);
            cJSON_AddNumberToObject(entry, "tx_bytes", (double)m->net[i].tx_bytes);
            cJSON_AddItemToObject(entry, "rx_rate", number_or_null(m->net[i].rx_rate));
            cJSON_AddItemToObject(entry, "tx_rate", number_or_null(m->net[i].tx_rate));
            cJSON_AddItemToArray(net, entry);
        }
        cJSON_AddItemToObject(metrics, "net", net);
    }
    cJSON_AddItemToObject(host, "metrics", metrics);
    cJSON *history = cJSON_CreateObject();
    cJSON *cpu = cJSON_CreateArray();
    cJSON *mem = cJSON_CreateArray();
    for (int i = 0; i < state->history_count; i++) {
        int index = (state->history_index - state->history_count + i + state->history_size) %
                    state->history_size;
        cJSON_AddItemToArray(cpu, number_or_null(state->cpu_history[index]));
        cJSON_AddItemToArray(mem, number_or_null(state->mem_history[index]));
    }
    cJSON_AddItemToObject(history, "cpu", cpu);
    cJSON_AddItemToObject(history, "mem", mem);
    cJSON_AddItemToObject(host, "history", history);
    pthread_mutex_unlock(&state->lock);
    return host;
}

cJSON *poller_hosts_json(Poller *poller) {
    cJSON *root = cJSON_CreateObject();
    cJSON *hosts = cJSON_CreateArray();
    pthread_mutex_lock(&poller->hosts_lock);
    for (int i = 0; i < poller->state_count; i++) {
        if (poller->states[i].used) {
            cJSON_AddItemToArray(hosts, host_to_json(&poller->states[i]));
        }
    }
    pthread_mutex_unlock(&poller->hosts_lock);
    cJSON_AddItemToObject(root, "hosts", hosts);
    return root;
}

cJSON *poller_host_json(Poller *poller, const char *host_id) {
    cJSON *result = NULL;
    pthread_mutex_lock(&poller->hosts_lock);
    for (int i = 0; i < poller->state_count; i++) {
        if (poller->states[i].used &&
            strcmp(poller->states[i].config.id, host_id) == 0) {
            result = host_to_json(&poller->states[i]);
            break;
        }
    }
    pthread_mutex_unlock(&poller->hosts_lock);
    return result;
}
