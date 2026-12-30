#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "metrics.h"
#include "util.h"

static int checks = 0;
static int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        checks++;                                                              \
        if (!(condition)) {                                                    \
            failures++;                                                        \
            fprintf(stderr, "FEHLER %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        }                                                                      \
    } while (0)

static const char *SAMPLE =
    "hostname:testhost\n"
    "os:Linux 6.1.0\n"
    "cpu_model:Test CPU 3000\n"
    "uptime_seconds:12345.5\n"
    "load1:0.5\n"
    "load5:0.4\n"
    "load15:0.3\n"
    "cpu:100 0 200 800 50 0 0 0\n"
    "mem_total_kb:1000000\n"
    "mem_available_kb:250000\n"
    "disk_total_kb:100000000\n"
    "disk_used_kb:40000000\n"
    "disk_use_percent:40\n"
    "net:eth0:1000:2000\n"
    "net:wlan0:500:700\n";

static void test_parse_metrics(void) {
    HostMetrics metrics;
    CHECK(parse_metrics(SAMPLE, &metrics) == 0);
    CHECK(strcmp(metrics.hostname, "testhost") == 0);
    CHECK(strcmp(metrics.os, "Linux 6.1.0") == 0);
    CHECK(strcmp(metrics.cpu_model, "Test CPU 3000") == 0);
    CHECK(fabs(metrics.uptime_seconds - 12345.5) < 0.01);
    CHECK(fabs(metrics.load1 - 0.5) < 0.001);
    CHECK(metrics.cpu.set == 1);
    CHECK(metrics.cpu.values[0] == 100);
    CHECK(metrics.cpu.values[3] == 800);
    CHECK(fabs(metrics.mem_total_kb - 1000000) < 0.01);
    CHECK(fabs(metrics.mem_available_kb - 250000) < 0.01);
    CHECK(fabs(metrics.disk_use_percent - 40.0) < 0.01);
    CHECK(metrics.net_count == 2);
    CHECK(strcmp(metrics.net[0].interface, "eth0") == 0);
    CHECK(metrics.net[0].rx_bytes == 1000);
    CHECK(metrics.net[0].tx_bytes == 2000);
    CHECK(strcmp(metrics.net[1].interface, "wlan0") == 0);
    CHECK(metrics.cpu_percent == UNKNOWN_VALUE);
}

static void test_parse_invalid(void) {
    HostMetrics metrics;
    CHECK(parse_metrics("kein gueltiges format\nnoch eine zeile\n", &metrics) != 0);
}

static void test_cpu_percent(void) {
    CpuCounters previous = {{100, 0, 200, 800, 50, 0, 0, 0}, 1};
    CpuCounters current = {{150, 0, 250, 1000, 60, 0, 0, 0}, 1};
    CHECK(cpu_percent(NULL, &current) == UNKNOWN_VALUE);
    CHECK(cpu_percent(&previous, NULL) == UNKNOWN_VALUE);
    double usage = cpu_percent(&previous, &current);
    CHECK(fabs(usage - 32.26) < 0.1);
    CHECK(cpu_percent(&current, &current) == UNKNOWN_VALUE);
    CpuCounters idle_prev = {{0, 0, 0, 100, 0, 0, 0, 0}, 1};
    CpuCounters idle_cur = {{0, 0, 0, 200, 0, 0, 0, 0}, 1};
    CHECK(fabs(cpu_percent(&idle_prev, &idle_cur) - 0.0) < 0.001);
    CpuCounters busy_prev = {{0, 0, 0, 100, 0, 0, 0, 0}, 1};
    CpuCounters busy_cur = {{100, 0, 0, 100, 0, 0, 0, 0}, 1};
    CHECK(fabs(cpu_percent(&busy_prev, &busy_cur) - 100.0) < 0.001);
}

static void test_mem_percent(void) {
    CHECK(fabs(mem_percent(1000000, 250000) - 75.0) < 0.001);
    CHECK(mem_percent(0, 250000) == UNKNOWN_VALUE);
    CHECK(mem_percent(1000, UNKNOWN_VALUE) == UNKNOWN_VALUE);
}

static void test_net_rates(void) {
    NetMetrics previous[1];
    memset(previous, 0, sizeof(previous));
    snprintf(previous[0].interface, sizeof(previous[0].interface), "eth0");
    previous[0].rx_bytes = 1000;
    previous[0].tx_bytes = 2000;
    NetMetrics current[1];
    memset(current, 0, sizeof(current));
    snprintf(current[0].interface, sizeof(current[0].interface), "eth0");
    current[0].rx_bytes = 1600;
    current[0].tx_bytes = 2600;
    compute_net_rates(current, 1, previous, 1, 2.0);
    CHECK(fabs(current[0].rx_rate - 300.0) < 0.01);
    CHECK(fabs(current[0].tx_rate - 300.0) < 0.01);
    compute_net_rates(current, 1, previous, 1, UNKNOWN_VALUE);
    CHECK(current[0].rx_rate == UNKNOWN_VALUE);
    NetMetrics other[1];
    memset(other, 0, sizeof(other));
    snprintf(other[0].interface, sizeof(other[0].interface), "wlan0");
    other[0].rx_bytes = 50;
    other[0].tx_bytes = 50;
    compute_net_rates(other, 1, previous, 1, 2.0);
    CHECK(other[0].rx_rate == UNKNOWN_VALUE);
}

static void test_config(void) {
    const char *path = "/tmp/dashboard_test_hosts.conf";
    FILE *file = fopen(path, "w");
    CHECK(file != NULL);
    fprintf(file,
            "poll_interval = 3\n"
            "ssh_timeout = 4\n"
            "history_size = 120\n"
            "\n"
            "[host server1]\n"
            "name = Mein Server\n"
            "address = 192.168.1.10\n"
            "port = 2222\n"
            "user = admin\n"
            "key_file = ~/.ssh/id_ed25519\n"
            "\n"
            "[host laptop]\n"
            "address = 192.168.1.23\n"
            "user = max\n");
    fclose(file);
    Settings settings;
    settings_defaults(&settings);
    CHECK(load_settings(path, &settings) == 0);
    CHECK(settings.poll_interval == 3);
    CHECK(settings.ssh_timeout == 4);
    CHECK(settings.history_size == 120);
    CHECK(settings.host_count == 2);
    CHECK(strcmp(settings.hosts[0].id, "server1") == 0);
    CHECK(strcmp(settings.hosts[0].name, "Mein Server") == 0);
    CHECK(strcmp(settings.hosts[0].address, "192.168.1.10") == 0);
    CHECK(settings.hosts[0].port == 2222);
    CHECK(strcmp(settings.hosts[0].user, "admin") == 0);
    CHECK(strcmp(settings.hosts[0].key_file, "~/.ssh/id_ed25519") == 0);
    CHECK(strcmp(settings.hosts[1].id, "laptop") == 0);
    CHECK(strcmp(settings.hosts[1].name, "laptop") == 0);
    CHECK(settings.hosts[1].port == 22);
    CHECK(load_settings("/tmp/gibt-es-nicht.conf", &settings) != 0);
    remove(path);
}

static void test_util(void) {
    char text[64] = "  hello world  ";
    trim(text);
    CHECK(strcmp(text, "hello world") == 0);
    char expanded[512];
    expand_path("~/.ssh/known_hosts", expanded, sizeof(expanded));
    const char *home = getenv("HOME");
    CHECK(home != NULL);
    char expected[512];
    snprintf(expected, sizeof(expected), "%s/.ssh/known_hosts", home);
    CHECK(strcmp(expanded, expected) == 0);
    expand_path("/etc/hosts", expanded, sizeof(expanded));
    CHECK(strcmp(expanded, "/etc/hosts") == 0);
    char token_a[128];
    char token_b[128];
    generate_token(token_a, sizeof(token_a));
    generate_token(token_b, sizeof(token_b));
    CHECK(strlen(token_a) == 48);
    CHECK(strcmp(token_a, token_b) != 0);
}

static void test_config_save(void) {
    Settings settings;
    settings_defaults(&settings);
    settings.poll_interval = 7;
    settings.host_count = 1;
    HostConfig *host = &settings.hosts[0];
    memset(host, 0, sizeof(*host));
    snprintf(host->id, sizeof(host->id), "server1");
    snprintf(host->name, sizeof(host->name), "Mein Server");
    snprintf(host->address, sizeof(host->address), "10.0.0.5");
    host->port = 2222;
    snprintf(host->user, sizeof(host->user), "admin");
    snprintf(host->key_file, sizeof(host->key_file), "~/.ssh/id_ed25519");
    const char *path = "/tmp/dashboard_save_test.conf";
    CHECK(save_settings(path, &settings) == 0);
    Settings loaded;
    settings_defaults(&loaded);
    CHECK(load_settings(path, &loaded) == 0);
    CHECK(loaded.poll_interval == 7);
    CHECK(loaded.host_count == 1);
    CHECK(strcmp(loaded.hosts[0].id, "server1") == 0);
    CHECK(strcmp(loaded.hosts[0].name, "Mein Server") == 0);
    CHECK(strcmp(loaded.hosts[0].address, "10.0.0.5") == 0);
    CHECK(loaded.hosts[0].port == 2222);
    CHECK(strcmp(loaded.hosts[0].user, "admin") == 0);
    CHECK(strcmp(loaded.hosts[0].key_file, "~/.ssh/id_ed25519") == 0);
    remove(path);
}

int main(void) {
    test_parse_metrics();
    test_parse_invalid();
    test_cpu_percent();
    test_mem_percent();
    test_net_rates();
    test_config();
    test_config_save();
    test_util();
    printf("%d Checks, %d Fehler\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
