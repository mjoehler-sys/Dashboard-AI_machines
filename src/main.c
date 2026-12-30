#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include <libssh2.h>

#include "config.h"
#include "http.h"
#include "poller.h"
#include "util.h"

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    if (libssh2_init(0) != 0) {
        fprintf(stderr, "libssh2-Initialisierung fehlgeschlagen\n");
        return 1;
    }
    Settings settings;
    settings_defaults(&settings);
    const char *config_path = getenv("DASHBOARD_CONFIG");
    if (config_path == NULL) {
        config_path = "hosts.conf";
    }
    if (load_settings(config_path, &settings) != 0) {
        fprintf(stderr,
                "Konfiguration '%s' nicht gefunden. Beispiel: hosts.example.conf kopieren und anpassen.\n",
                config_path);
        return 1;
    }
    const char *token = getenv("DASHBOARD_TOKEN");
    if (token != NULL && token[0] != '\0') {
        snprintf(settings.token, sizeof(settings.token), "%s", token);
    } else {
        generate_token(settings.token, sizeof(settings.token));
        printf("DASHBOARD_TOKEN nicht gesetzt, generiertes Token: %s\n", settings.token);
    }
    const char *known_hosts = getenv("DASHBOARD_KNOWN_HOSTS");
    if (known_hosts != NULL && known_hosts[0] != '\0') {
        snprintf(settings.known_hosts, sizeof(settings.known_hosts), "%s", known_hosts);
    }
    Poller poller;
    if (poller_init(&poller, &settings, config_path) != 0) {
        fprintf(stderr, "Poller konnte nicht gestartet werden\n");
        return 1;
    }
    poller_start(&poller);
    const char *bind_address = getenv("DASHBOARD_HOST");
    if (bind_address == NULL) {
        bind_address = "127.0.0.1";
    }
    const char *port_env = getenv("DASHBOARD_PORT");
    int port = port_env != NULL ? atoi(port_env) : 8000;
    printf("Dashboard läuft auf http://%s:%d (%d Rechner konfiguriert)\n",
           bind_address, port, settings.host_count);
    fflush(stdout);
    int result = http_serve(&settings, &poller, bind_address, port);
    poller_stop(&poller);
    libssh2_exit();
    return result == 0 ? 0 : 1;
}
