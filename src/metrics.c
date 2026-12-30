#include "metrics.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void metrics_init(HostMetrics *metrics) {
    memset(metrics, 0, sizeof(*metrics));
    metrics->uptime_seconds = UNKNOWN_VALUE;
    metrics->load1 = UNKNOWN_VALUE;
    metrics->load5 = UNKNOWN_VALUE;
    metrics->load15 = UNKNOWN_VALUE;
    metrics->cpu_percent = UNKNOWN_VALUE;
    metrics->mem_percent = UNKNOWN_VALUE;
    metrics->mem_total_kb = UNKNOWN_VALUE;
    metrics->mem_available_kb = UNKNOWN_VALUE;
    metrics->disk_use_percent = UNKNOWN_VALUE;
    metrics->disk_total_kb = UNKNOWN_VALUE;
    metrics->disk_used_kb = UNKNOWN_VALUE;
}

static double parse_double(const char *value) {
    return strtod(value, NULL);
}

static void parse_cpu(const char *value, CpuCounters *cpu) {
    char buffer[512];
    snprintf(buffer, sizeof(buffer), "%s", value);
    char *saveptr = NULL;
    char *token = strtok_r(buffer, " ", &saveptr);
    int index = 0;
    while (token != NULL && index < CPU_FIELD_COUNT) {
        cpu->values[index++] = strtoull(token, NULL, 10);
        token = strtok_r(NULL, " ", &saveptr);
    }
    cpu->set = index == CPU_FIELD_COUNT ? 1 : 0;
}

static void parse_net(const char *value, HostMetrics *metrics) {
    if (metrics->net_count >= MAX_NET_IFACES) {
        return;
    }
    NetMetrics *entry = &metrics->net[metrics->net_count];
    memset(entry, 0, sizeof(*entry));
    entry->rx_rate = UNKNOWN_VALUE;
    entry->tx_rate = UNKNOWN_VALUE;
    if (sscanf(value, "%31[^:]:%llu:%llu", entry->interface,
               &entry->rx_bytes, &entry->tx_bytes) == 3) {
        metrics->net_count++;
    }
}

int parse_metrics(const char *text, HostMetrics *metrics) {
    metrics_init(metrics);
    char buffer[16384];
    snprintf(buffer, sizeof(buffer), "%s", text);
    int recognized = 0;
    char *saveptr = NULL;
    char *line = strtok_r(buffer, "\n", &saveptr);
    while (line != NULL) {
        char *separator = strchr(line, ':');
        if (separator != NULL) {
            *separator = '\0';
            const char *key = line;
            const char *value = separator + 1;
            if (strcmp(key, "cpu") == 0) {
                parse_cpu(value, &metrics->cpu);
                recognized = 1;
            } else if (strcmp(key, "net") == 0) {
                parse_net(value, metrics);
                recognized = 1;
            } else if (strcmp(key, "hostname") == 0) {
                snprintf(metrics->hostname, sizeof(metrics->hostname), "%s", value);
                recognized = 1;
            } else if (strcmp(key, "os") == 0) {
                snprintf(metrics->os, sizeof(metrics->os), "%s", value);
                recognized = 1;
            } else if (strcmp(key, "cpu_model") == 0) {
                snprintf(metrics->cpu_model, sizeof(metrics->cpu_model), "%s", value);
                recognized = 1;
            } else if (strcmp(key, "uptime_seconds") == 0) {
                metrics->uptime_seconds = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "load1") == 0) {
                metrics->load1 = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "load5") == 0) {
                metrics->load5 = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "load15") == 0) {
                metrics->load15 = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "mem_total_kb") == 0) {
                metrics->mem_total_kb = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "mem_available_kb") == 0) {
                metrics->mem_available_kb = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "disk_total_kb") == 0) {
                metrics->disk_total_kb = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "disk_used_kb") == 0) {
                metrics->disk_used_kb = parse_double(value);
                recognized = 1;
            } else if (strcmp(key, "disk_use_percent") == 0) {
                metrics->disk_use_percent = parse_double(value);
                recognized = 1;
            }
        }
        line = strtok_r(NULL, "\n", &saveptr);
    }
    return recognized ? 0 : -1;
}

double cpu_percent(const CpuCounters *previous, const CpuCounters *current) {
    if (previous == NULL || current == NULL || !previous->set || !current->set) {
        return UNKNOWN_VALUE;
    }
    unsigned long long previous_total = 0;
    unsigned long long current_total = 0;
    for (int i = 0; i < CPU_FIELD_COUNT; i++) {
        previous_total += previous->values[i];
        current_total += current->values[i];
    }
    if (current_total <= previous_total) {
        return UNKNOWN_VALUE;
    }
    unsigned long long total_delta = current_total - previous_total;
    long long idle_delta =
        (long long)(current->values[3] + current->values[4]) -
        (long long)(previous->values[3] + previous->values[4]);
    double usage = (1.0 - (double)idle_delta / (double)total_delta) * 100.0;
    if (usage < 0.0) {
        usage = 0.0;
    }
    if (usage > 100.0) {
        usage = 100.0;
    }
    return usage;
}

double mem_percent(double total_kb, double available_kb) {
    if (total_kb <= 0.0 || available_kb < 0.0) {
        return UNKNOWN_VALUE;
    }
    double usage = (1.0 - available_kb / total_kb) * 100.0;
    if (usage < 0.0) {
        usage = 0.0;
    }
    if (usage > 100.0) {
        usage = 100.0;
    }
    return usage;
}

void compute_net_rates(NetMetrics *current, int current_count,
                       const NetMetrics *previous, int previous_count,
                       double interval_seconds) {
    for (int i = 0; i < current_count; i++) {
        current[i].rx_rate = UNKNOWN_VALUE;
        current[i].tx_rate = UNKNOWN_VALUE;
        if (interval_seconds <= 0.0) {
            continue;
        }
        for (int j = 0; j < previous_count; j++) {
            if (strcmp(current[i].interface, previous[j].interface) == 0) {
                if (current[i].rx_bytes >= previous[j].rx_bytes) {
                    current[i].rx_rate =
                        (double)(current[i].rx_bytes - previous[j].rx_bytes) / interval_seconds;
                }
                if (current[i].tx_bytes >= previous[j].tx_bytes) {
                    current[i].tx_rate =
                        (double)(current[i].tx_bytes - previous[j].tx_bytes) / interval_seconds;
                }
                break;
            }
        }
    }
}
