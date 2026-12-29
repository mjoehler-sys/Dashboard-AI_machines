#include "terminal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>

#include "cJSON.h"
#include "ssh.h"
#include "util.h"
#include "websocket.h"

typedef struct {
    int ws_fd;
    SshShell shell;
    pthread_mutex_t write_lock;
    pthread_mutex_t ssh_lock;
    atomic_int stop;
} TerminalBridge;

static size_t json_escape(const char *source, size_t length,
                          char *destination, size_t destination_size) {
    size_t used = 0;
    for (size_t i = 0; i < length && used + 8 < destination_size; i++) {
        unsigned char c = (unsigned char)source[i];
        const char *replacement = NULL;
        switch (c) {
            case '"': replacement = "\\\""; break;
            case '\\': replacement = "\\\\"; break;
            case '\b': replacement = "\\b"; break;
            case '\f': replacement = "\\f"; break;
            case '\n': replacement = "\\n"; break;
            case '\r': replacement = "\\r"; break;
            case '\t': replacement = "\\t"; break;
            default: break;
        }
        if (replacement != NULL) {
            size_t replacement_length = strlen(replacement);
            memcpy(destination + used, replacement, replacement_length);
            used += replacement_length;
        } else if (c < 0x20) {
            used += (size_t)snprintf(destination + used, destination_size - used,
                                     "\\u%04x", c);
        } else {
            destination[used++] = (char)c;
        }
    }
    return used;
}

static void send_message(TerminalBridge *bridge, const char *type,
                         const char *data, size_t length) {
    size_t buffer_size = length * 6 + strlen(type) + 64;
    char *buffer = malloc(buffer_size);
    if (buffer == NULL) {
        return;
    }
    int prefix_length = snprintf(buffer, buffer_size, "{\"type\":\"%s\",\"data\":\"", type);
    size_t used = (size_t)prefix_length;
    used += json_escape(data, length, buffer + used, buffer_size - used);
    buffer[used++] = '"';
    buffer[used++] = '}';
    ws_send_frame(bridge->ws_fd, 1, buffer, used, &bridge->write_lock);
    free(buffer);
}

static void wait_for_socket(int fd, int writable) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval tv = {0, 100000};
    if (writable) {
        select(fd + 1, NULL, &set, NULL, &tv);
    } else {
        select(fd + 1, &set, NULL, NULL, &tv);
    }
}

static void *ssh_to_ws_thread(void *argument) {
    TerminalBridge *bridge = argument;
    char buffer[4096];
    while (!atomic_load(&bridge->stop)) {
        pthread_mutex_lock(&bridge->ssh_lock);
        ssize_t received = libssh2_channel_read(bridge->shell.channel, buffer, sizeof(buffer));
        pthread_mutex_unlock(&bridge->ssh_lock);
        if (received == LIBSSH2_ERROR_EAGAIN) {
            wait_for_socket(bridge->shell.socket_fd, 0);
            continue;
        }
        if (received <= 0) {
            break;
        }
        send_message(bridge, "output", buffer, (size_t)received);
    }
    atomic_store(&bridge->stop, 1);
    shutdown(bridge->ws_fd, SHUT_RD);
    return NULL;
}

static int ssh_write(TerminalBridge *bridge, const char *data, size_t length) {
    size_t written_total = 0;
    pthread_mutex_lock(&bridge->ssh_lock);
    while (written_total < length && !atomic_load(&bridge->stop)) {
        ssize_t written = libssh2_channel_write(bridge->shell.channel, data + written_total,
                                                length - written_total);
        if (written == LIBSSH2_ERROR_EAGAIN) {
            pthread_mutex_unlock(&bridge->ssh_lock);
            wait_for_socket(bridge->shell.socket_fd, 1);
            pthread_mutex_lock(&bridge->ssh_lock);
            continue;
        }
        if (written < 0) {
            break;
        }
        written_total += (size_t)written;
    }
    pthread_mutex_unlock(&bridge->ssh_lock);
    return written_total == length ? 0 : -1;
}

static void handle_text_message(TerminalBridge *bridge, const char *text) {
    cJSON *message = cJSON_Parse(text);
    if (message == NULL) {
        return;
    }
    cJSON *type = cJSON_GetObjectItem(message, "type");
    if (cJSON_IsString(type) && type->valuestring != NULL) {
        if (strcmp(type->valuestring, "input") == 0) {
            cJSON *data = cJSON_GetObjectItem(message, "data");
            if (cJSON_IsString(data) && data->valuestring != NULL) {
                ssh_write(bridge, data->valuestring, strlen(data->valuestring));
            }
        } else if (strcmp(type->valuestring, "resize") == 0) {
            cJSON *cols = cJSON_GetObjectItem(message, "cols");
            cJSON *rows = cJSON_GetObjectItem(message, "rows");
            if (cJSON_IsNumber(cols) && cJSON_IsNumber(rows)) {
                pthread_mutex_lock(&bridge->ssh_lock);
                libssh2_channel_request_pty_size(bridge->shell.channel,
                                                 cols->valueint, rows->valueint);
                pthread_mutex_unlock(&bridge->ssh_lock);
            }
        }
    }
    cJSON_Delete(message);
}

int terminal_handle(int fd, const HostConfig *config, const Settings *settings) {
    TerminalBridge bridge;
    memset(&bridge, 0, sizeof(bridge));
    bridge.ws_fd = fd;
    bridge.shell.socket_fd = -1;
    pthread_mutex_init(&bridge.write_lock, NULL);
    pthread_mutex_init(&bridge.ssh_lock, NULL);
    atomic_init(&bridge.stop, 0);
    char error[256] = {0};
    if (ssh_shell_open(config, settings, &bridge.shell, error, sizeof(error)) != 0) {
        send_message(&bridge, "error", error, strlen(error));
        pthread_mutex_destroy(&bridge.write_lock);
        pthread_mutex_destroy(&bridge.ssh_lock);
        return -1;
    }
    libssh2_session_set_blocking(bridge.shell.session, 0);
    pthread_t thread;
    int thread_started = pthread_create(&thread, NULL, ssh_to_ws_thread, &bridge) == 0;
    char buffer[8192];
    int opcode = 0;
    while (!atomic_load(&bridge.stop)) {
        int received = ws_read_message(fd, buffer, sizeof(buffer) - 1, &opcode);
        if (received < 0 || opcode == 8) {
            break;
        }
        if (opcode == 9) {
            ws_send_frame(fd, 0x0a, buffer, (size_t)received, &bridge.write_lock);
            continue;
        }
        if (opcode != 1) {
            continue;
        }
        buffer[received] = '\0';
        handle_text_message(&bridge, buffer);
    }
    atomic_store(&bridge.stop, 1);
    if (thread_started) {
        pthread_join(thread, NULL);
    }
    ssh_shell_close(&bridge.shell);
    pthread_mutex_destroy(&bridge.write_lock);
    pthread_mutex_destroy(&bridge.ssh_lock);
    return 0;
}
