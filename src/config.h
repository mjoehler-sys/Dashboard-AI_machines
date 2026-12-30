#ifndef CONFIG_H
#define CONFIG_H

#define MAX_HOSTS 32
#define MAX_NET_IFACES 16

typedef struct {
    char id[64];
    char name[64];
    char address[256];
    int port;
    char user[64];
    char key_file[512];
    char password[256];
} HostConfig;

typedef struct {
    HostConfig hosts[MAX_HOSTS];
    int host_count;
    int poll_interval;
    int ssh_timeout;
    int history_size;
    char known_hosts[512];
    char token[128];
} Settings;

void settings_defaults(Settings *settings);
int load_settings(const char *path, Settings *settings);
int save_settings(const char *path, const Settings *settings);

#endif
