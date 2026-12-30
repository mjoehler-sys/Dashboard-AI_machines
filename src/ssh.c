#include "ssh.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "util.h"

static void set_error(char *error, size_t error_size, const char *message) {
    snprintf(error, error_size, "%s", message);
}

static void set_session_error(LIBSSH2_SESSION *session, char *error,
                              size_t error_size, const char *prefix) {
    char *message = NULL;
    int length = 0;
    libssh2_session_last_error(session, &message, &length, 0);
    if (message != NULL && length > 0) {
        snprintf(error, error_size, "%s: %.*s", prefix, length, message);
    } else {
        set_error(error, error_size, prefix);
    }
}

static int tcp_connect(const char *host, int port, int timeout_seconds,
                       char *error, size_t error_size) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char service[16];
    snprintf(service, sizeof(service), "%d", port);
    struct addrinfo *addresses = NULL;
    int rc = getaddrinfo(host, service, &hints, &addresses);
    if (rc != 0) {
        snprintf(error, error_size, "Adresse nicht auflösbar: %s", gai_strerror(rc));
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *ai = addresses; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            fd_set write_set;
            FD_ZERO(&write_set);
            FD_SET(fd, &write_set);
            struct timeval tv = {timeout_seconds, 0};
            rc = select(fd + 1, NULL, &write_set, NULL, &tv);
            if (rc > 0) {
                int connect_error = 0;
                socklen_t length = sizeof(connect_error);
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &connect_error, &length);
                rc = connect_error == 0 ? 0 : -1;
            } else {
                rc = -1;
            }
        }
        if (rc == 0) {
            fcntl(fd, F_SETFL, flags);
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0) {
        snprintf(error, error_size, "Verbindung zu %s:%d fehlgeschlagen", host, port);
    }
    return fd;
}

int ssh_ping(const HostConfig *config, const Settings *settings,
             double *ping_ms, char *error, size_t error_size) {
    double start = monotonic_seconds();
    int fd = tcp_connect(config->address, config->port, settings->ssh_timeout,
                         error, error_size);
    if (fd < 0) {
        return -1;
    }
    *ping_ms = (monotonic_seconds() - start) * 1000.0;
    close(fd);
    return 0;
}

static int verify_host_key(LIBSSH2_SESSION *session, const HostConfig *config,
                           const Settings *settings, char *error, size_t error_size) {
    char path[512];
    expand_path(settings->known_hosts, path, sizeof(path));
    LIBSSH2_KNOWNHOSTS *known = libssh2_knownhost_init(session);
    if (known == NULL) {
        set_error(error, error_size, "known_hosts konnte nicht initialisiert werden");
        return -1;
    }
    if (libssh2_knownhost_readfile(known, path, LIBSSH2_KNOWNHOST_FILE_OPENSSH) < 0) {
        libssh2_knownhost_free(known);
        snprintf(error, error_size,
                 "known_hosts nicht lesbar (%s). Bitte einmalig 'ssh %s@%s' ausführen.",
                 path, config->user, config->address);
        return -1;
    }
    size_t key_length = 0;
    int key_type = 0;
    const char *key = libssh2_session_hostkey(session, &key_length, &key_type);
    if (key == NULL) {
        libssh2_knownhost_free(known);
        set_error(error, error_size, "Der Rechner hat keinen Host-Schlüssel gesendet");
        return -1;
    }
    int type_mask = LIBSSH2_KNOWNHOST_TYPE_PLAIN | LIBSSH2_KNOWNHOST_KEYENC_RAW;
    switch (key_type) {
        case LIBSSH2_HOSTKEY_TYPE_RSA:
            type_mask |= LIBSSH2_KNOWNHOST_KEY_SSHRSA;
            break;
        case LIBSSH2_HOSTKEY_TYPE_DSS:
            type_mask |= LIBSSH2_KNOWNHOST_KEY_SSHDSS;
            break;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:
            type_mask |= LIBSSH2_KNOWNHOST_KEY_ECDSA_256;
            break;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:
            type_mask |= LIBSSH2_KNOWNHOST_KEY_ECDSA_384;
            break;
        case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:
            type_mask |= LIBSSH2_KNOWNHOST_KEY_ECDSA_521;
            break;
        case LIBSSH2_HOSTKEY_TYPE_ED25519:
            type_mask |= LIBSSH2_KNOWNHOST_KEY_ED25519;
            break;
        default:
            libssh2_knownhost_free(known);
            set_error(error, error_size, "Unbekannter Host-Schlüssel-Typ");
            return -1;
    }
    struct libssh2_knownhost *host = NULL;
    int check = libssh2_knownhost_checkp(known, config->address, config->port,
                                         key, key_length, type_mask, &host);
    libssh2_knownhost_free(known);
    if (check == LIBSSH2_KNOWNHOST_CHECK_MATCH) {
        return 0;
    }
    if (check == LIBSSH2_KNOWNHOST_CHECK_MISMATCH) {
        set_error(error, error_size,
                  "Host-Schlüssel stimmt nicht mit known_hosts überein!");
    } else {
        snprintf(error, error_size,
                 "Host-Schlüssel unbekannt. Bitte einmalig 'ssh %s@%s' im Terminal ausführen und mit 'yes' bestätigen.",
                 config->user, config->address);
    }
    return -1;
}

static int authenticate(LIBSSH2_SESSION *session, const HostConfig *config,
                        char *error, size_t error_size) {
    if (config->user[0] == '\0') {
        set_error(error, error_size, "Kein SSH-Benutzer konfiguriert");
        return -1;
    }
    const char *user = config->user;
    if (config->key_file[0] != '\0') {
        char key_path[512];
        expand_path(config->key_file, key_path, sizeof(key_path));
        if (libssh2_userauth_publickey_fromfile(session, user, NULL, key_path, NULL) == 0) {
            return 0;
        }
        set_session_error(session, error, error_size, "Login mit SSH-Schlüssel fehlgeschlagen");
        return -1;
    }
    if (config->password[0] != '\0') {
        if (libssh2_userauth_password(session, user, config->password) == 0) {
            return 0;
        }
        set_session_error(session, error, error_size, "Login mit Passwort fehlgeschlagen");
        return -1;
    }
    LIBSSH2_AGENT *agent = libssh2_agent_init(session);
    if (agent != NULL && libssh2_agent_connect(agent) == 0 &&
        libssh2_agent_list_identities(agent) == 0) {
        struct libssh2_agent_publickey *identity = NULL;
        struct libssh2_agent_publickey *previous = NULL;
        while (libssh2_agent_get_identity(agent, &identity, previous) == 0 && identity != NULL) {
            if (libssh2_agent_userauth(agent, user, identity) == 0) {
                libssh2_agent_disconnect(agent);
                libssh2_agent_free(agent);
                return 0;
            }
            previous = identity;
        }
    }
    if (agent != NULL) {
        libssh2_agent_disconnect(agent);
        libssh2_agent_free(agent);
    }
    set_error(error, error_size,
              "SSH-Login fehlgeschlagen. key_file oder password in der Konfiguration setzen.");
    return -1;
}

static LIBSSH2_SESSION *open_session(const HostConfig *config, const Settings *settings,
                                     int *fd_out, char *error, size_t error_size) {
    int fd = tcp_connect(config->address, config->port, settings->ssh_timeout,
                         error, error_size);
    if (fd < 0) {
        return NULL;
    }
    LIBSSH2_SESSION *session = libssh2_session_init();
    if (session == NULL) {
        close(fd);
        set_error(error, error_size, "SSH-Session konnte nicht erstellt werden");
        return NULL;
    }
    libssh2_session_set_timeout(session, settings->ssh_timeout * 1000L);
    if (libssh2_session_handshake(session, fd) != 0) {
        set_session_error(session, error, error_size, "SSH-Handshake fehlgeschlagen");
        libssh2_session_free(session);
        close(fd);
        return NULL;
    }
    if (verify_host_key(session, config, settings, error, error_size) != 0 ||
        authenticate(session, config, error, error_size) != 0) {
        libssh2_session_free(session);
        close(fd);
        return NULL;
    }
    *fd_out = fd;
    return session;
}

int ssh_run_metrics(const HostConfig *config, const Settings *settings,
                    const char *script, char *output, size_t output_size,
                    char *error, size_t error_size) {
    int fd = -1;
    LIBSSH2_SESSION *session = open_session(config, settings, &fd, error, error_size);
    if (session == NULL) {
        return -1;
    }
    int result = -1;
    LIBSSH2_CHANNEL *channel = libssh2_channel_open_session(session);
    if (channel == NULL) {
        set_session_error(session, error, error_size, "SSH-Kanal fehlgeschlagen");
        goto cleanup;
    }
    if (libssh2_channel_process_startup(channel, "exec", sizeof("exec") - 1,
                                        "sh -s", strlen("sh -s")) != 0) {
        set_session_error(session, error, error_size, "Befehl konnte nicht gestartet werden");
        goto cleanup_channel;
    }
    size_t script_length = strlen(script);
    size_t written_total = 0;
    while (written_total < script_length) {
        ssize_t written = libssh2_channel_write(channel, script + written_total,
                                                script_length - written_total);
        if (written < 0) {
            set_session_error(session, error, error_size, "Skript konnte nicht übertragen werden");
            goto cleanup_channel;
        }
        written_total += (size_t)written;
    }
    libssh2_channel_send_eof(channel);
    size_t used = 0;
    while (used + 1 < output_size) {
        ssize_t received = libssh2_channel_read(channel, output + used, output_size - 1 - used);
        if (received == 0) {
            break;
        }
        if (received < 0) {
            set_session_error(session, error, error_size, "Metriken konnten nicht gelesen werden");
            goto cleanup_channel;
        }
        used += (size_t)received;
    }
    output[used] = '\0';
    if (used == 0) {
        set_error(error, error_size, "Der Rechner hat keine Metriken geliefert");
        goto cleanup_channel;
    }
    result = 0;

cleanup_channel:
    libssh2_channel_close(channel);
    libssh2_channel_free(channel);
cleanup:
    libssh2_session_disconnect(session, "done");
    libssh2_session_free(session);
    close(fd);
    return result;
}

int ssh_shell_open(const HostConfig *config, const Settings *settings,
                   SshShell *shell, char *error, size_t error_size) {
    memset(shell, 0, sizeof(*shell));
    shell->socket_fd = -1;
    int fd = -1;
    LIBSSH2_SESSION *session = open_session(config, settings, &fd, error, error_size);
    if (session == NULL) {
        return -1;
    }
    LIBSSH2_CHANNEL *channel = libssh2_channel_open_session(session);
    if (channel == NULL) {
        set_session_error(session, error, error_size, "SSH-Kanal fehlgeschlagen");
        goto fail;
    }
    if (libssh2_channel_request_pty_ex(channel, "xterm-256color",
                                       strlen("xterm-256color"), NULL, 0,
                                       80, 24, 0, 0) != 0) {
        set_session_error(session, error, error_size, "Terminal konnte nicht angefordert werden");
        goto fail_channel;
    }
    if (libssh2_channel_shell(channel) != 0) {
        set_session_error(session, error, error_size, "Shell konnte nicht gestartet werden");
        goto fail_channel;
    }
    shell->session = session;
    shell->channel = channel;
    shell->socket_fd = fd;
    return 0;

fail_channel:
    libssh2_channel_free(channel);
fail:
    libssh2_session_free(session);
    close(fd);
    return -1;
}

void ssh_shell_close(SshShell *shell) {
    if (shell->channel != NULL) {
        libssh2_channel_close(shell->channel);
        libssh2_channel_free(shell->channel);
        shell->channel = NULL;
    }
    if (shell->session != NULL) {
        libssh2_session_disconnect(shell->session, "done");
        libssh2_session_free(shell->session);
        shell->session = NULL;
    }
    if (shell->socket_fd >= 0) {
        close(shell->socket_fd);
        shell->socket_fd = -1;
    }
}
