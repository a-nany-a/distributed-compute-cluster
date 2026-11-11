#include "net.h"
#include "proto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <stdint.h>

static int send_all(int fd, const void *buffer, uint32_t length)
{
    const char *p = buffer;
    uint32_t sent = 0;

    while (sent < length) {
        ssize_t n = send(fd, p + sent, length - sent, 0);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        if (n == 0)
            return -1;

        sent += (uint32_t)n;
    }

    return 0;
}

static int recv_all(int fd, void *buffer, uint32_t length)
{
    char *p = buffer;
    uint32_t received = 0;

    while (received < length) {
        ssize_t n = recv(fd, p + received,
                         length - received, 0);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        if (n == 0)
            return -1;

        received += (uint32_t)n;
    }

    return 0;
}

int send_msg(int fd, uint32_t type,
             const void *payload, uint32_t len)
{
    if (len > MAX_PAYLOAD || (len > 0 && payload == NULL))
        return -1;

    uint32_t header[2];
    header[0] = htonl(type);
    header[1] = htonl(len);

    if (send_all(fd, header, sizeof(header)) < 0)
        return -1;

    if (len > 0 && send_all(fd, payload, len) < 0)
        return -1;

    return 0;
}

int recv_msg(int fd, uint32_t *type,
             void **payload, uint32_t *len)
{
    if (!type || !payload || !len)
        return -1;

    *payload = NULL;
    *len = 0;

    uint32_t header[2];

    if (recv_all(fd, header, sizeof(header)) < 0)
        return -1;

    *type = ntohl(header[0]);
    *len = ntohl(header[1]);

    if (*len > MAX_PAYLOAD)
        return -1;

    if (*len == 0)
        return 0;

    *payload = malloc(*len);

    if (*payload == NULL) {
        *len = 0;
        return -1;
    }

    if (recv_all(fd, *payload, *len) < 0) {
        free(*payload);
        *payload = NULL;
        *len = 0;
        return -1;
    }

    return 0;
}
