#ifndef METRICS_H
#define METRICS_H

#include "config.h"

#define CPU_FIELD_COUNT 8
#define UNKNOWN_VALUE (-1.0)

typedef struct {
    unsigned long long values[CPU_FIELD_COUNT];
    int set;
} CpuCounters;

typedef struct {
    char interface[32];
    unsigned long long rx_bytes;
    unsigned long long tx_bytes;
    double rx_rate;
    double tx_rate;
} NetMetrics;

typedef struct {
    char hostname[64];
    char os[128];
    char cpu_model[128];
    double uptime_seconds;
    double load1;
    double load5;
    double load15;
    double cpu_percent;
    double mem_percent;
    double mem_total_kb;
    double mem_available_kb;
    double disk_use_percent;
    double disk_total_kb;
    double disk_used_kb;
    NetMetrics net[MAX_NET_IFACES];
    int net_count;
    CpuCounters cpu;
} HostMetrics;

void metrics_init(HostMetrics *metrics);
int parse_metrics(const char *text, HostMetrics *metrics);
double cpu_percent(const CpuCounters *previous, const CpuCounters *current);
double mem_percent(double total_kb, double available_kb);
void compute_net_rates(NetMetrics *current, int current_count,
                       const NetMetrics *previous, int previous_count,
                       double interval_seconds);

#endif
