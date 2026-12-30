#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>

double monotonic_seconds(void);
void trim(char *text);
int write_all(int fd, const void *buffer, size_t length);
int read_exact(int fd, void *buffer, size_t length);
void expand_path(const char *input, char *output, size_t output_size);
void generate_token(char *output, size_t output_size);

#endif
