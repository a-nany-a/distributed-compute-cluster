#include "net.h"
#include "proto.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <stdint.h>

/*
 * Send all bytes, handling partial sends and interruptions.
 * Prevent SIGPIPE when the peer has disconnected.
 */
static int send_all(int fd, const void *buffer, uint32_t length)
{
    const char *p = buffer;
    uint32_t sent = 0;

#ifdef SO_NOSIGPIPE
    /*
     * macOS: prevent this socket from generating SIGPIPE.
     */
    int no_sigpipe = 1;

    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE,
                   &no_sigpipe, sizeof(no_sigpipe)) < 0) {
        return -1;
    }
#endif

    while (sent < length) {

#ifdef MSG_NOSIGNAL
        /* Linux: suppress SIGPIPE for this send operation. */
        ssize_t n = send(fd, p + sent,
                         length - sent, MSG_NOSIGNAL);
#else
        /* macOS: SO_NOSIGPIPE was configured above. */
        ssize_t n = send(fd, p + sent,
                         length - sent, 0);
#endif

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

/*
 * Receive exactly the requested number of bytes.
 * Handles partial receives and interruptions.
 */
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

/*
 * Send a framed message:
 * [4-byte message type][4-byte payload length][payload]
 */
int send_msg(int fd, uint32_t type,
             const void *payload, uint32_t len)
{
    if (len > MAX_PAYLOAD ||
        (len > 0 && payload == NULL)) {
        return -1;
    }

    uint32_t header[2];

    header[0] = htonl(type);
    header[1] = htonl(len);

    if (send_all(fd, header, sizeof(header)) < 0)
        return -1;

    if (len > 0 && send_all(fd, payload, len) < 0)
        return -1;

    return 0;
}

/*
 * Receive a framed message.
 * The caller owns the returned payload and must free it.
 */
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
