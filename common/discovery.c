#include "discovery.h"
#include "../common/proto.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>

static int wait_for_response(
    int sock,
    char *scheduler_ip,
    int ip_size,
    uint16_t *scheduler_port
) {
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(sock, &readfds);

    struct timeval timeout;
    timeout.tv_sec = OSN_DISCOVERY_TIMEOUT_S;
    timeout.tv_usec = 0;

    int ready = select(sock + 1, &readfds, NULL, NULL, &timeout);

    if (ready <= 0)
        return -1;

    char buffer[128];
    struct sockaddr_in sender;
    socklen_t sender_len = sizeof(sender);

    ssize_t received = recvfrom(
        sock, buffer, sizeof(buffer) - 1, 0,
        (struct sockaddr *)&sender, &sender_len
    );

    if (received <= 0)
        return -1;

    buffer[received] = '\0';

    unsigned int port;
    char extra;

    int fields = sscanf(
        buffer,
        OSN_DISCOVER_REPLY " %u %c",
        &port,
        &extra
    );

    if (fields != 1 || port < 1 || port > 65535)
        return -1;

    if (inet_ntop(AF_INET, &sender.sin_addr,
                  scheduler_ip, ip_size) == NULL)
        return -1;

    *scheduler_port = (uint16_t)port;
    return 0;
}

int discover_scheduler(
    uint16_t discovery_port,
    char *scheduler_ip,
    int ip_size,
    uint16_t *scheduler_port
) {
    if (!scheduler_ip || ip_size <= 0 || !scheduler_port)
        return -1;

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        perror("socket");
        return -1;
    }

    int broadcast = 1;

    if (setsockopt(sock, SOL_SOCKET, SO_BROADCAST,
                   &broadcast, sizeof(broadcast)) < 0) {
        perror("setsockopt SO_BROADCAST");
        close(sock);
        return -1;
    }

    struct sockaddr_in destinations[2];
    memset(destinations, 0, sizeof(destinations));

    for (int i = 0; i < 2; i++) {
        destinations[i].sin_family = AF_INET;
        destinations[i].sin_port = htons(discovery_port);
    }

    destinations[0].sin_addr.s_addr = INADDR_BROADCAST;
    inet_pton(AF_INET, "127.0.0.1", &destinations[1].sin_addr);

    for (int attempt = 1;
         attempt <= OSN_DISCOVERY_ATTEMPTS;
         attempt++) {

        printf("[Client] Discovery attempt %d/%d...\n",
               attempt, OSN_DISCOVERY_ATTEMPTS);

        for (int i = 0; i < 2; i++) {
            if (sendto(sock, OSN_DISCOVER_REQ,
                       strlen(OSN_DISCOVER_REQ), 0,
                       (struct sockaddr *)&destinations[i],
                       sizeof(destinations[i])) < 0) {
                perror("sendto");
            }
        }

        if (wait_for_response(sock, scheduler_ip, ip_size,
                              scheduler_port) == 0) {
            printf("[Client] Scheduler found at %s:%u\n",
                   scheduler_ip, *scheduler_port);
            close(sock);
            return 0;
        }

        printf("[Client] No valid discovery response.\n");
    }

    close(sock);
    return -1;
}
