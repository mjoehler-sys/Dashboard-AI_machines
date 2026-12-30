#ifndef HTTP_H
#define HTTP_H

#include "config.h"
#include "poller.h"

int http_serve(const Settings *settings, Poller *poller,
               const char *bind_address, int port);

#endif
