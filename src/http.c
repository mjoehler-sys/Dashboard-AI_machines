#include "http.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include "cJSON.h"
#include "terminal.h"
#include "util.h"
#include "websocket.h"

#define REQUEST_BUFFER_SIZE 16384

typedef struct {
    int fd;
    const Settings *settings;
    Poller *poller;
} ConnectionArgs;

static const char *content_type_for(const char *path) {
    const char *dot = strrchr(path, '.');
    if (dot == NULL) {
        return "application/octet-stream";
    }
    if (strcmp(dot, ".html") == 0) {
        return "text/html; charset=utf-8";
    }
    if (strcmp(dot, ".css") == 0) {
        return "text/css";
    }
    if (strcmp(dot, ".js") == 0) {
        return "application/javascript";
    }
    return "application/octet-stream";
}

static int send_response(int fd, int status, const char *content_type,
                         const char *body, size_t body_length) {
    const char *status_text = "OK";
    if (status == 400) status_text = "Bad Request";
    if (status == 401) status_text = "Unauthorized";
    if (status == 404) status_text = "Not Found";
    if (status == 500) status_text = "Internal Server Error";
    char header[512];
    int header_length = snprintf(header, sizeof(header),
                                 "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n"
                                 "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                                 status, status_text, content_type, body_length);
    if (write_all(fd, header, (size_t)header_length) != 0) {
        return -1;
    }
    if (body_length > 0) {
        return write_all(fd, body, body_length);
    }
    return 0;
}

static int send_json(int fd, int status, cJSON *json) {
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (text == NULL) {
        return send_response(fd, 500, "text/plain", "{}", 2);
    }
    int rc = send_response(fd, status, "application/json", text, strlen(text));
    cJSON_free(text);
    return rc;
}

static int send_detail(int fd, int status, const char *detail) {
    cJSON *error = cJSON_CreateObject();
    cJSON_AddStringToObject(error, "detail", detail);
    return send_json(fd, status, error);
}

static int token_matches(const char *provided, const char *expected) {
    size_t provided_length = strlen(provided);
    size_t expected_length = strlen(expected);
    size_t length = provided_length > expected_length ? provided_length : expected_length;
    unsigned char difference = (unsigned char)(provided_length ^ expected_length);
    for (size_t i = 0; i < length; i++) {
        char a = i < provided_length ? provided[i] : 0;
        char b = i < expected_length ? expected[i] : 0;
        difference |= (unsigned char)(a ^ b);
    }
    return difference == 0;
}

static int find_header(const char *request, const char *name,
                       char *value, size_t value_size) {
    size_t name_length = strlen(name);
    const char *line = strstr(request, "\r\n");
    if (line == NULL) {
        return -1;
    }
    line += 2;
    while (*line != '\0') {
        const char *end = strstr(line, "\r\n");
        if (end == NULL) {
            end = line + strlen(line);
        }
        if ((size_t)(end - line) > name_length &&
            strncasecmp(line, name, name_length) == 0 && line[name_length] == ':') {
            const char *start = line + name_length + 1;
            while (start < end && *start == ' ') {
                start++;
            }
            size_t length = (size_t)(end - start);
            if (length >= value_size) {
                length = value_size - 1;
            }
            memcpy(value, start, length);
            value[length] = '\0';
            return 0;
        }
        if (*end == '\0') {
            break;
        }
        line = end + 2;
    }
    return -1;
}

static int query_param(const char *query, const char *name,
                       char *value, size_t value_size) {
    size_t name_length = strlen(name);
    const char *position = query;
    while (position != NULL && *position != '\0') {
        const char *end = strchr(position, '&');
        size_t length = end != NULL ? (size_t)(end - position) : strlen(position);
        if (length > name_length && strncmp(position, name, name_length) == 0 &&
            position[name_length] == '=') {
            size_t param_length = length - name_length - 1;
            if (param_length >= value_size) {
                param_length = value_size - 1;
            }
            memcpy(value, position + name_length + 1, param_length);
            value[param_length] = '\0';
            return 0;
        }
        position = end != NULL ? end + 1 : NULL;
    }
    return -1;
}

static void serve_static(int fd, const char *path) {
    if (strstr(path, "..") != NULL) {
        send_detail(fd, 400, "Ungültiger Pfad");
        return;
    }
    const char *static_dir = getenv("DASHBOARD_STATIC");
    if (static_dir == NULL) {
        static_dir = "static";
    }
    char file_path[1024];
    if (strncmp(path, "/static/", 8) == 0) {
        snprintf(file_path, sizeof(file_path), "%s/%s", static_dir, path + 8);
    } else {
        snprintf(file_path, sizeof(file_path), "%s/index.html", static_dir);
    }
    FILE *file = fopen(file_path, "rb");
    if (file == NULL) {
        send_detail(fd, 404, "Nicht gefunden");
        return;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size < 0 || size > 64 * 1024 * 1024) {
        fclose(file);
        send_detail(fd, 500, "Datei zu groß");
        return;
    }
    char *body = malloc((size_t)size > 0 ? (size_t)size : 1);
    if (body == NULL || fread(body, 1, (size_t)size, file) != (size_t)size) {
        free(body);
        fclose(file);
        send_detail(fd, 500, "Datei konnte nicht gelesen werden");
        return;
    }
    fclose(file);
    send_response(fd, 200, content_type_for(file_path), body, (size_t)size);
    free(body);
}

static void handle_api(int fd, const Settings *settings, Poller *poller,
                       const char *path, const char *request) {
    char authorization[256];
    if (find_header(request, "Authorization", authorization, sizeof(authorization)) != 0 ||
        strncmp(authorization, "Bearer ", 7) != 0 ||
        !token_matches(authorization + 7, settings->token)) {
        send_detail(fd, 401, "Ungültiges oder fehlendes Token");
        return;
    }
    if (strcmp(path, "/api/hosts") == 0) {
        send_json(fd, 200, poller_hosts_json(poller));
        return;
    }
    if (strncmp(path, "/api/hosts/", 11) == 0) {
        cJSON *host = poller_host_json(poller, path + 11);
        if (host == NULL) {
            send_detail(fd, 404, "Host nicht gefunden");
            return;
        }
        send_json(fd, 200, host);
        return;
    }
    send_detail(fd, 404, "Nicht gefunden");
}

static const HostConfig *find_host(const Settings *settings, const char *host_id) {
    for (int i = 0; i < settings->host_count; i++) {
        if (strcmp(settings->hosts[i].id, host_id) == 0) {
            return &settings->hosts[i];
        }
    }
    return NULL;
}

static void handle_terminal_websocket(int fd, const Settings *settings,
                                      const char *host_id, const char *query,
                                      const char *request) {
    const HostConfig *config = find_host(settings, host_id);
    if (config == NULL) {
        send_detail(fd, 404, "Host nicht gefunden");
        return;
    }
    char token[128];
    if (query == NULL || query_param(query, "token", token, sizeof(token)) != 0 ||
        !token_matches(token, settings->token)) {
        send_detail(fd, 401, "Ungültiges oder fehlendes Token");
        return;
    }
    char key[256];
    if (find_header(request, "Sec-WebSocket-Key", key, sizeof(key)) != 0) {
        send_detail(fd, 400, "WebSocket-Handshake fehlt");
        return;
    }
    if (ws_accept(fd, key) != 0) {
        return;
    }
    terminal_handle(fd, config, settings);
}

static void handle_connection(int fd, const Settings *settings, Poller *poller) {
    char buffer[REQUEST_BUFFER_SIZE];
    size_t used = 0;
    while (used + 1 < sizeof(buffer)) {
        ssize_t received = read(fd, buffer + used, sizeof(buffer) - 1 - used);
        if (received <= 0) {
            return;
        }
        used += (size_t)received;
        buffer[used] = '\0';
        if (strstr(buffer, "\r\n\r\n") != NULL) {
            break;
        }
    }
    buffer[used] = '\0';
    char method[8] = {0};
    char path[1024] = {0};
    char version[16] = {0};
    if (sscanf(buffer, "%7s %1023s %15s", method, path, version) != 3 ||
        strcmp(method, "GET") != 0) {
        send_detail(fd, 400, "Ungültige Anfrage");
        return;
    }
    char *query = strchr(path, '?');
    if (query != NULL) {
        *query = '\0';
        query++;
    }
    if (strncmp(path, "/ws/terminal/", 13) == 0) {
        handle_terminal_websocket(fd, settings, path + 13, query, buffer);
        return;
    }
    if (strncmp(path, "/api/", 5) == 0) {
        handle_api(fd, settings, poller, path, buffer);
        return;
    }
    serve_static(fd, path);
}

static void *connection_thread(void *argument) {
    ConnectionArgs *args = argument;
    handle_connection(args->fd, args->settings, args->poller);
    close(args->fd);
    free(args);
    return NULL;
}

int http_serve(const Settings *settings, Poller *poller,
               const char *bind_address, int port) {
    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0) {
        perror("socket");
        return -1;
    }
    int enabled = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, bind_address, &address.sin_addr) != 1) {
        fprintf(stderr, "Ungültige Bind-Adresse: %s\n", bind_address);
        close(server);
        return -1;
    }
    if (bind(server, (struct sockaddr *)&address, sizeof(address)) != 0) {
        perror("bind");
        close(server);
        return -1;
    }
    if (listen(server, 16) != 0) {
        perror("listen");
        close(server);
        return -1;
    }
    while (1) {
        int fd = accept(server, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        struct timeval send_timeout = {5, 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_timeout, sizeof(send_timeout));
        ConnectionArgs *args = malloc(sizeof(*args));
        if (args == NULL) {
            close(fd);
            continue;
        }
        args->fd = fd;
        args->settings = settings;
        args->poller = poller;
        pthread_t thread;
        if (pthread_create(&thread, NULL, connection_thread, args) == 0) {
            pthread_detach(thread);
        } else {
            close(fd);
            free(args);
        }
    }
    close(server);
    return 0;
}
