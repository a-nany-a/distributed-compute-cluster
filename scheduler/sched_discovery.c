#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "hooks.h"
#include "log.h"

int discovery_open(uint16_t udp_port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;

    int enabled = 1;
    struct sockaddr_in local = {0};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(udp_port);

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) < 0)
        goto fail;
#ifdef SO_REUSEPORT
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &enabled, sizeof(enabled)) < 0)
        goto fail;
#endif

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        goto fail;

    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0)
        goto fail;

    return fd;

fail:
    log_line("SCHEDULER", "UDP discovery setup failed: %s", strerror(errno));
    close(fd);
    return -1;
}

void discovery_handle(int fd, uint16_t tcp_port)
{
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer);
    char request[sizeof(OSN_DISCOVER_REQ)];

    ssize_t n = recvfrom(fd, request, sizeof(request), 0,
                         (struct sockaddr *)&peer, &peer_len);
    if (n != (ssize_t)(sizeof(OSN_DISCOVER_REQ) - 1) ||
        memcmp(request, OSN_DISCOVER_REQ, sizeof(OSN_DISCOVER_REQ) - 1) != 0)
        return;

    char reply[64];
    int length = snprintf(reply, sizeof(reply), OSN_DISCOVER_REPLY " %u",
                          (unsigned)tcp_port);
    if (length < 0 || (size_t)length >= sizeof(reply))
        return;

    if (sendto(fd, reply, (size_t)length, 0,
               (struct sockaddr *)&peer, peer_len) < 0)
        log_line("SCHEDULER", "UDP discovery reply failed: %s", strerror(errno));
}