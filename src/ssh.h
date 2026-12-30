#ifndef SSH_H
#define SSH_H

#include <stddef.h>

#include <libssh2.h>

#include "config.h"

typedef struct {
    LIBSSH2_SESSION *session;
    LIBSSH2_CHANNEL *channel;
    int socket_fd;
} SshShell;

int ssh_ping(const HostConfig *config, const Settings *settings,
             double *ping_ms, char *error, size_t error_size);

int ssh_run_metrics(const HostConfig *config, const Settings *settings,
                    const char *script, char *output, size_t output_size,
                    char *error, size_t error_size);

int ssh_shell_open(const HostConfig *config, const Settings *settings,
                   SshShell *shell, char *error, size_t error_size);
void ssh_shell_close(SshShell *shell);

#endif
