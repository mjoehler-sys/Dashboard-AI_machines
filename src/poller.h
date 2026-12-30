#ifndef POLLER_H
#define POLLER_H

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>

#include "cJSON.h"
#include "config.h"
#include "metrics.h"

typedef struct Poller Poller;

typedef struct {
    HostConfig config;
    Poller *owner;
    pthread_mutex_t lock;
    pthread_t thread;
    int thread_started;
    int initialized;
    int used;
    atomic_int stop;
    char status[16];
    char error[256];
    double ping_ms;
    HostMetrics metrics;
    int has_metrics;
    CpuCounters previous_cpu;
    NetMetrics previous_net[MAX_NET_IFACES];
    int previous_net_count;
    double previous_net_time;
    double *cpu_history;
    double *mem_history;
    int history_size;
    int history_count;
    int history_index;
} HostState;

struct Poller {
    Settings *settings;
    HostState states[MAX_HOSTS];
    int state_count;
    char script[8192];
    atomic_int stop;
    pthread_mutex_t hosts_lock;
    char config_path[512];
};

int poller_init(Poller *poller, Settings *settings, const char *config_path);
int poller_start(Poller *poller);
void poller_stop(Poller *poller);
int poller_add_host(Poller *poller, const HostConfig *config,
                    char *error, size_t error_size);
int poller_remove_host(Poller *poller, const char *host_id,
                       char *error, size_t error_size);
int poller_save_config(Poller *poller);
cJSON *poller_hosts_json(Poller *poller);
cJSON *poller_host_json(Poller *poller, const char *host_id);

#endif
