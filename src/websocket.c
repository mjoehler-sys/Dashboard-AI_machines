#include "websocket.h"

#include <openssl/evp.h>
#include <stdio.h>
#include <string.h>

#include "util.h"

int ws_accept(int fd, const char *client_key) {
    char combined[512];
    snprintf(combined, sizeof(combined), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
             client_key);
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_length = 0;
    if (EVP_Digest(combined, strlen(combined), digest, &digest_length,
                   EVP_sha1(), NULL) != 1) {
        return -1;
    }
    unsigned char encoded[64];
    int encoded_length = EVP_EncodeBlock(encoded, digest, (int)digest_length);
    if (encoded_length < 0 || (size_t)encoded_length >= sizeof(encoded)) {
        return -1;
    }
    encoded[encoded_length] = '\0';
    char response[512];
    int length = snprintf(response, sizeof(response),
                          "HTTP/1.1 101 Switching Protocols\r\n"
                          "Upgrade: websocket\r\n"
                          "Connection: Upgrade\r\n"
                          "Sec-WebSocket-Accept: %s\r\n\r\n",
                          encoded);
    return write_all(fd, response, (size_t)length);
}

int ws_read_message(int fd, char *buffer, size_t buffer_size, int *opcode) {
    unsigned char header[2];
    if (read_exact(fd, header, 2) != 0) {
        return -1;
    }
    int fin = (header[0] & 0x80) != 0;
    *opcode = header[0] & 0x0f;
    int masked = (header[1] & 0x80) != 0;
    unsigned long long length = header[1] & 0x7f;
    if (length == 126) {
        unsigned char extended[2];
        if (read_exact(fd, extended, 2) != 0) {
            return -1;
        }
        length = ((unsigned long long)extended[0] << 8) | extended[1];
    } else if (length == 127) {
        unsigned char extended[8];
        if (read_exact(fd, extended, 8) != 0) {
            return -1;
        }
        length = 0;
        for (int i = 0; i < 8; i++) {
            length = (length << 8) | extended[i];
        }
    }
    if (!fin || !masked || length >= buffer_size || length > 1024 * 1024) {
        return -1;
    }
    unsigned char mask[4];
    if (read_exact(fd, mask, 4) != 0) {
        return -1;
    }
    if (length > 0 && read_exact(fd, buffer, (size_t)length) != 0) {
        return -1;
    }
    for (unsigned long long i = 0; i < length; i++) {
        buffer[i] = (char)(buffer[i] ^ mask[i % 4]);
    }
    return (int)length;
}

int ws_send_frame(int fd, int opcode, const char *data, size_t length,
                  pthread_mutex_t *write_lock) {
    unsigned char header[10];
    size_t header_length = 0;
    header[header_length++] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (length <= 125) {
        header[header_length++] = (unsigned char)length;
    } else if (length <= 65535) {
        header[header_length++] = 126;
        header[header_length++] = (unsigned char)((length >> 8) & 0xff);
        header[header_length++] = (unsigned char)(length & 0xff);
    } else {
        header[header_length++] = 127;
        for (int i = 7; i >= 0; i--) {
            header[header_length++] = (unsigned char)((length >> (i * 8)) & 0xff);
        }
    }
    pthread_mutex_lock(write_lock);
    int rc = write_all(fd, header, header_length);
    if (rc == 0 && length > 0) {
        rc = write_all(fd, data, length);
    }
    pthread_mutex_unlock(write_lock);
    return rc;
}
