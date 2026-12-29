#ifndef POLLER_H
#define POLLER_H

#include <pthread.h>
#include <stdatomic.h>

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
    char status[16];
    char error[256];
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
    const Settings *settings;
    HostState states[MAX_HOSTS];
    int state_count;
    char script[8192];
    atomic_int stop;
};

int poller_init(Poller *poller, const Settings *settings);
int poller_start(Poller *poller);
void poller_stop(Poller *poller);
cJSON *poller_hosts_json(Poller *poller);
cJSON *poller_host_json(Poller *poller, const char *host_id);

#endif
