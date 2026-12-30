#include "http.h"

#include <arpa/inet.h>
#include <ctype.h>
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
#define MAX_BODY_SIZE 65536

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
    if (status == 201) status_text = "Created";
    if (status == 400) status_text = "Bad Request";
    if (status == 401) status_text = "Unauthorized";
    if (status == 404) status_text = "Not Found";
    if (status == 409) status_text = "Conflict";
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

static int authorized(const Settings *settings, const char *request) {
    char authorization[256];
    if (find_header(request, "Authorization", authorization, sizeof(authorization)) != 0 ||
        strncmp(authorization, "Bearer ", 7) != 0) {
        return 0;
    }
    return token_matches(authorization + 7, settings->token);
}

static int valid_host_id(const char *id) {
    size_t length = strlen(id);
    if (length == 0 || length >= 64) {
        return 0;
    }
    for (const char *p = id; *p != '\0'; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_' && *p != '.') {
            return 0;
        }
    }
    return 1;
}

static void copy_json_string(char *destination, size_t size, cJSON *item) {
    if (cJSON_IsString(item) && item->valuestring != NULL) {
        snprintf(destination, size, "%s", item->valuestring);
    }
}

static void handle_add_host(int fd, Poller *poller, const char *body) {
    cJSON *json = cJSON_Parse(body != NULL ? body : "");
    if (json == NULL) {
        send_detail(fd, 400, "Ungültiges JSON");
        return;
    }
    cJSON *id = cJSON_GetObjectItem(json, "id");
    cJSON *address = cJSON_GetObjectItem(json, "address");
    cJSON *user = cJSON_GetObjectItem(json, "user");
    if (!cJSON_IsString(id) || id->valuestring == NULL ||
        !cJSON_IsString(address) || address->valuestring == NULL ||
        !cJSON_IsString(user) || user->valuestring == NULL ||
        address->valuestring[0] == '\0' || user->valuestring[0] == '\0') {
        cJSON_Delete(json);
        send_detail(fd, 400, "id, address und user sind Pflichtfelder");
        return;
    }
    if (!valid_host_id(id->valuestring)) {
        cJSON_Delete(json);
        send_detail(fd, 400,
                    "Ungültige ID: nur Buchstaben, Ziffern, -, _ und . (max. 63 Zeichen)");
        return;
    }
    HostConfig config;
    memset(&config, 0, sizeof(config));
    config.port = 22;
    snprintf(config.id, sizeof(config.id), "%s", id->valuestring);
    snprintf(config.name, sizeof(config.name), "%s", id->valuestring);
    snprintf(config.address, sizeof(config.address), "%s", address->valuestring);
    snprintf(config.user, sizeof(config.user), "%s", user->valuestring);
    copy_json_string(config.name, sizeof(config.name), cJSON_GetObjectItem(json, "name"));
    if (config.name[0] == '\0') {
        snprintf(config.name, sizeof(config.name), "%s", config.id);
    }
    copy_json_string(config.key_file, sizeof(config.key_file),
                     cJSON_GetObjectItem(json, "key_file"));
    copy_json_string(config.password, sizeof(config.password),
                     cJSON_GetObjectItem(json, "password"));
    cJSON *port = cJSON_GetObjectItem(json, "port");
    if (cJSON_IsNumber(port)) {
        if (port->valueint < 1 || port->valueint > 65535) {
            cJSON_Delete(json);
            send_detail(fd, 400, "Ungültiger Port");
            return;
        }
        config.port = port->valueint;
    }
    cJSON_Delete(json);
    char error[256] = {0};
    int result = poller_add_host(poller, &config, error, sizeof(error));
    if (result == 1) {
        send_detail(fd, 409, error);
        return;
    }
    if (result != 0) {
        send_detail(fd, 400, error);
        return;
    }
    if (poller_save_config(poller) != 0) {
        send_detail(fd, 500,
                    "Rechner hinzugefügt, aber die Konfigurationsdatei konnte nicht gespeichert werden");
        return;
    }
    send_json(fd, 201, poller_host_json(poller, config.id));
}

static void handle_remove_host(int fd, Poller *poller, const char *host_id) {
    char error[256] = {0};
    if (poller_remove_host(poller, host_id, error, sizeof(error)) != 0) {
        send_detail(fd, 404, error);
        return;
    }
    if (poller_save_config(poller) != 0) {
        send_detail(fd, 500,
                    "Rechner entfernt, aber die Konfigurationsdatei konnte nicht gespeichert werden");
        return;
    }
    cJSON *response = cJSON_CreateObject();
    cJSON_AddBoolToObject(response, "ok", 1);
    send_json(fd, 200, response);
}

static void handle_api(int fd, const Settings *settings, Poller *poller,
                       const char *method, const char *path,
                       const char *request, const char *body) {
    if (!authorized(settings, request)) {
        send_detail(fd, 401, "Ungültiges oder fehlendes Token");
        return;
    }
    if (strcmp(method, "GET") == 0 && strcmp(path, "/api/hosts") == 0) {
        send_json(fd, 200, poller_hosts_json(poller));
        return;
    }
    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/hosts") == 0) {
        handle_add_host(fd, poller, body);
        return;
    }
    if (strncmp(path, "/api/hosts/", 11) == 0) {
        const char *host_id = path + 11;
        if (strcmp(method, "GET") == 0) {
            cJSON *host = poller_host_json(poller, host_id);
            if (host == NULL) {
                send_detail(fd, 404, "Host nicht gefunden");
                return;
            }
            send_json(fd, 200, host);
            return;
        }
        if (strcmp(method, "DELETE") == 0) {
            handle_remove_host(fd, poller, host_id);
            return;
        }
    }
    send_detail(fd, 404, "Nicht gefunden");
}

static int find_host(Poller *poller, const char *host_id, HostConfig *out) {
    int found = -1;
    pthread_mutex_lock(&poller->hosts_lock);
    for (int i = 0; i < poller->settings->host_count; i++) {
        if (strcmp(poller->settings->hosts[i].id, host_id) == 0) {
            *out = poller->settings->hosts[i];
            found = 0;
            break;
        }
    }
    pthread_mutex_unlock(&poller->hosts_lock);
    return found;
}

static void handle_terminal_websocket(int fd, const Settings *settings, Poller *poller,
                                      const char *host_id, const char *query,
                                      const char *request) {
    HostConfig config;
    if (find_host(poller, host_id, &config) != 0) {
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
    terminal_handle(fd, &config, settings);
}

static char *read_body(int fd, const char *buffer, size_t used, size_t header_end) {
    char content_length_header[64];
    long content_length = 0;
    if (find_header(buffer, "Content-Length", content_length_header,
                    sizeof(content_length_header)) == 0) {
        content_length = atol(content_length_header);
    }
    if (content_length < 0 || content_length > MAX_BODY_SIZE) {
        return NULL;
    }
    char *body = malloc((size_t)content_length + 1);
    if (body == NULL) {
        return NULL;
    }
    size_t available = used - header_end;
    size_t to_copy = available < (size_t)content_length ? available : (size_t)content_length;
    memcpy(body, buffer + header_end, to_copy);
    size_t have = to_copy;
    while (have < (size_t)content_length) {
        ssize_t received = read(fd, body + have, (size_t)content_length - have);
        if (received <= 0) {
            free(body);
            return NULL;
        }
        have += (size_t)received;
    }
    body[content_length] = '\0';
    return body;
}

static void handle_connection(int fd, const Settings *settings, Poller *poller) {
    char buffer[REQUEST_BUFFER_SIZE];
    size_t used = 0;
    size_t header_end = 0;
    while (used + 1 < sizeof(buffer)) {
        ssize_t received = read(fd, buffer + used, sizeof(buffer) - 1 - used);
        if (received <= 0) {
            return;
        }
        used += (size_t)received;
        buffer[used] = '\0';
        char *end = strstr(buffer, "\r\n\r\n");
        if (end != NULL) {
            header_end = (size_t)(end - buffer) + 4;
            break;
        }
    }
    if (header_end == 0) {
        send_detail(fd, 400, "Ungültige Anfrage");
        return;
    }
    char method[8] = {0};
    char path[1024] = {0};
    char version[16] = {0};
    if (sscanf(buffer, "%7s %1023s %15s", method, path, version) != 3) {
        send_detail(fd, 400, "Ungültige Anfrage");
        return;
    }
    char *body = NULL;
    if (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0) {
        body = read_body(fd, buffer, used, header_end);
        if (body == NULL) {
            send_detail(fd, 400, "Anfragetext fehlt oder ist zu groß");
            return;
        }
    }
    char *query = strchr(path, '?');
    if (query != NULL) {
        *query = '\0';
        query++;
    }
    if (strcmp(method, "GET") == 0 && strncmp(path, "/ws/terminal/", 13) == 0) {
        handle_terminal_websocket(fd, settings, poller, path + 13, query, buffer);
        free(body);
        return;
    }
    if (strncmp(path, "/api/", 5) == 0) {
        handle_api(fd, settings, poller, method, path, buffer, body);
        free(body);
        return;
    }
    if (strcmp(method, "GET") == 0) {
        serve_static(fd, path);
    } else {
        send_detail(fd, 400, "Ungültige Anfrage");
    }
    free(body);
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
