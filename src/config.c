#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

void settings_defaults(Settings *settings) {
    memset(settings, 0, sizeof(*settings));
    settings->poll_interval = 5;
    settings->ssh_timeout = 8;
    settings->history_size = 60;
    const char *home = getenv("HOME");
    snprintf(settings->known_hosts, sizeof(settings->known_hosts), "%s/.ssh/known_hosts",
             home != NULL ? home : ".");
}

static void copy_value(char *destination, size_t size, const char *value) {
    size_t length = strlen(value);
    if (length >= size) {
        length = size - 1;
    }
    memmove(destination, value, length);
    destination[length] = '\0';
}

int load_settings(const char *path, Settings *settings) {
    FILE *file = fopen(path, "r");
    if (file == NULL) {
        return -1;
    }
    char line[1024];
    HostConfig *current = NULL;
    while (fgets(line, sizeof(line), file) != NULL) {
        trim(line);
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }
        if (line[0] == '[') {
            char *end = strchr(line, ']');
            if (end == NULL) {
                continue;
            }
            *end = '\0';
            current = NULL;
            if (strncmp(line, "[host ", 6) == 0 && settings->host_count < MAX_HOSTS) {
                current = &settings->hosts[settings->host_count++];
                memset(current, 0, sizeof(*current));
                current->port = 22;
                copy_value(current->id, sizeof(current->id), line + 6);
                copy_value(current->name, sizeof(current->name), current->id);
            }
            continue;
        }
        char *equals = strchr(line, '=');
        if (equals == NULL) {
            continue;
        }
        *equals = '\0';
        char *key = line;
        char *value = equals + 1;
        trim(key);
        trim(value);
        if (current != NULL) {
            if (strcmp(key, "name") == 0) {
                copy_value(current->name, sizeof(current->name), value);
            } else if (strcmp(key, "address") == 0) {
                copy_value(current->address, sizeof(current->address), value);
            } else if (strcmp(key, "port") == 0) {
                current->port = atoi(value);
            } else if (strcmp(key, "user") == 0) {
                copy_value(current->user, sizeof(current->user), value);
            } else if (strcmp(key, "key_file") == 0) {
                copy_value(current->key_file, sizeof(current->key_file), value);
            } else if (strcmp(key, "password") == 0) {
                copy_value(current->password, sizeof(current->password), value);
            }
        } else {
            if (strcmp(key, "poll_interval") == 0) {
                settings->poll_interval = atoi(value);
            } else if (strcmp(key, "ssh_timeout") == 0) {
                settings->ssh_timeout = atoi(value);
            } else if (strcmp(key, "history_size") == 0) {
                settings->history_size = atoi(value);
            } else if (strcmp(key, "known_hosts") == 0) {
                copy_value(settings->known_hosts, sizeof(settings->known_hosts), value);
            }
        }
    }
    fclose(file);
    if (settings->poll_interval < 1) {
        settings->poll_interval = 5;
    }
    if (settings->ssh_timeout < 1) {
        settings->ssh_timeout = 8;
    }
    if (settings->history_size < 2 || settings->history_size > 10000) {
        settings->history_size = 60;
    }
    return 0;
}
