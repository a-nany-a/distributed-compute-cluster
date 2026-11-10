#include "discovery.h"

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

#define DISCOVERY_ATTEMPTS 3
#define DISCOVERY_TIMEOUT 2
#define DISCOVERY_REQUEST "OSN_DISCOVER"

int discover_scheduler(uint16_t discovery_port,
                       char *scheduler_ip,
                       int ip_size,
                       uint16_t *scheduler_port) {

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

    struct sockaddr_in destination;
    memset(&destination, 0, sizeof(destination));

    destination.sin_family = AF_INET;
    destination.sin_port = htons(discovery_port);
    destination.sin_addr.s_addr = INADDR_BROADCAST;

    for (int attempt = 1;
         attempt <= DISCOVERY_ATTEMPTS;
         attempt++) {

        printf("[Client] Discovery attempt %d/%d...\n",
               attempt, DISCOVERY_ATTEMPTS);

        if (sendto(sock,
                   DISCOVERY_REQUEST,
                   strlen(DISCOVERY_REQUEST),
                   0,
                   (struct sockaddr *)&destination,
                   sizeof(destination)) < 0) {
            perror("sendto");
            continue;
        }

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);

        struct timeval timeout;
        timeout.tv_sec = DISCOVERY_TIMEOUT;
        timeout.tv_usec = 0;

        int ready = select(sock + 1, &readfds,
                           NULL, NULL, &timeout);

        if (ready < 0) {
            if (errno == EINTR) {
                attempt--;
                continue;
            }

            perror("select");
            break;
        }

        if (ready == 0) {
            printf("[Client] No discovery response.\n");
            continue;
        }

        char buffer[256];

        struct sockaddr_in sender;
        socklen_t sender_len = sizeof(sender);

        ssize_t received = recvfrom(
            sock, buffer, sizeof(buffer) - 1, 0,
            (struct sockaddr *)&sender, &sender_len
        );

        if (received < 0) {
            perror("recvfrom");
            continue;
        }

        buffer[received] = '\0';

        char response_ip[64];
        unsigned int response_port;
        char extra;

        int fields = sscanf(buffer,
                            "OSN_SCHEDULER %63s %u %c",
                            response_ip,
                            &response_port,
                            &extra);

        if (fields != 2 || response_port < 1 ||
            response_port > 65535 ||
            strlen(response_ip) >= (size_t)ip_size) {
            printf("[Client] Invalid discovery response.\n");
            continue;
        }

        struct in_addr parsed_ip;

        if (inet_pton(AF_INET, response_ip, &parsed_ip) != 1) {
            printf("[Client] Invalid scheduler IP.\n");
            continue;
        }

        strcpy(scheduler_ip, response_ip);
        *scheduler_port = (uint16_t)response_port;

        printf("[Client] Scheduler found at %s:%u\n",
               scheduler_ip, *scheduler_port);

        close(sock);
        return 0;
    }

    close(sock);
    return -1;
}
