#ifndef WEBSOCKET_H
#define WEBSOCKET_H

#include <pthread.h>
#include <stddef.h>

int ws_accept(int fd, const char *client_key);
int ws_read_message(int fd, char *buffer, size_t buffer_size, int *opcode);
int ws_send_frame(int fd, int opcode, const char *data, size_t length,
                  pthread_mutex_t *write_lock);

#endif
