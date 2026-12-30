#include "util.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

double monotonic_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

void trim(char *text) {
    char *start = text;
    while (*start && isspace((unsigned char)*start)) {
        start++;
    }
    if (start != text) {
        memmove(text, start, strlen(start) + 1);
    }
    size_t length = strlen(text);
    while (length > 0 && isspace((unsigned char)text[length - 1])) {
        text[--length] = '\0';
    }
}

int write_all(int fd, const void *buffer, size_t length) {
    const char *position = buffer;
    size_t remaining = length;
    while (remaining > 0) {
        ssize_t written = write(fd, position, remaining);
        if (written <= 0) {
            return -1;
        }
        position += written;
        remaining -= (size_t)written;
    }
    return 0;
}

int read_exact(int fd, void *buffer, size_t length) {
    char *position = buffer;
    size_t remaining = length;
    while (remaining > 0) {
        ssize_t received = read(fd, position, remaining);
        if (received <= 0) {
            return -1;
        }
        position += received;
        remaining -= (size_t)received;
    }
    return 0;
}

void expand_path(const char *input, char *output, size_t output_size) {
    if (input[0] == '~' && (input[1] == '/' || input[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home == NULL) {
            home = ".";
        }
        snprintf(output, output_size, "%s%s", home, input + 1);
    } else {
        snprintf(output, output_size, "%s", input);
    }
}

void generate_token(char *output, size_t output_size) {
    unsigned char random_bytes[24];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read_exact(fd, random_bytes, sizeof(random_bytes)) != 0) {
        snprintf(output, output_size, "bitte-DASHBOARD_TOKEN-setzen");
        if (fd >= 0) {
            close(fd);
        }
        return;
    }
    close(fd);
    static const char hex[] = "0123456789abcdef";
    size_t needed = sizeof(random_bytes) * 2 + 1;
    if (output_size < needed) {
        output[0] = '\0';
        return;
    }
    for (size_t i = 0; i < sizeof(random_bytes); i++) {
        output[i * 2] = hex[random_bytes[i] >> 4];
        output[i * 2 + 1] = hex[random_bytes[i] & 0x0f];
    }
    output[needed - 1] = '\0';
}
