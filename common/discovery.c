#include "discovery.h"
#include "proto.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>

#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>

#define MAX_DISCOVERY_DESTINATIONS 32

/*
 * Wait for a valid Scheduler response until the discovery deadline.
 *
 * Invalid or unrelated UDP datagrams do not terminate discovery.
 */
static int wait_for_response(int sock,
                             char *scheduler_ip,
                             int ip_size,
                             uint16_t *scheduler_port)
{
    struct timespec deadline;

    if (clock_gettime(CLOCK_MONOTONIC, &deadline) < 0)
        return -1;

    deadline.tv_sec += OSN_DISCOVERY_TIMEOUT_S;

    for (;;) {
        struct timespec now;

        if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
            return -1;

        time_t seconds_left = deadline.tv_sec - now.tv_sec;
        long nanoseconds_left = deadline.tv_nsec - now.tv_nsec;

        if (nanoseconds_left < 0) {
            seconds_left--;
            nanoseconds_left += 1000000000L;
        }

        if (seconds_left < 0 ||
            (seconds_left == 0 && nanoseconds_left <= 0))
            return -1;

        struct timeval timeout;
        timeout.tv_sec = seconds_left;
        timeout.tv_usec = (suseconds_t)(nanoseconds_left / 1000L);

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);

        int ready = select(sock + 1, &readfds, NULL, NULL, &timeout);

        if (ready < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        if (ready == 0)
            return -1;

        char buffer[128];
        struct sockaddr_in sender;
        socklen_t sender_len = sizeof(sender);

        ssize_t received = recvfrom(
            sock,
            buffer,
            sizeof(buffer) - 1,
            0,
            (struct sockaddr *)&sender,
            &sender_len
        );

        if (received < 0) {
            if (errno == EINTR ||
                errno == EAGAIN ||
                errno == EWOULDBLOCK)
                continue;

            return -1;
        }

        if (received == 0 || sender.sin_family != AF_INET)
            continue;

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
            continue;

        if (inet_ntop(
                AF_INET,
                &sender.sin_addr,
                scheduler_ip,
                (socklen_t)ip_size) == NULL)
            continue;

        *scheduler_port = (uint16_t)port;
        return 0;
    }
}

/*
 * Add a broadcast destination, avoiding duplicates.
 */
static void add_destination(
    struct sockaddr_in destinations[],
    int *count,
    int capacity,
    const struct in_addr *address,
    uint16_t port)
{
    for (int i = 0; i < *count; i++) {
        if (destinations[i].sin_addr.s_addr == address->s_addr)
            return;
    }

    if (*count >= capacity)
        return;

    struct sockaddr_in *destination = &destinations[*count];

    memset(destination, 0, sizeof(*destination));

    destination->sin_family = AF_INET;
    destination->sin_port = htons(port);
    destination->sin_addr = *address;

    (*count)++;
}

/*
 * Collect broadcast addresses from active IPv4 interfaces.
 */
static int collect_destinations(
    uint16_t discovery_port,
    struct sockaddr_in destinations[],
    int capacity)
{
    int count = 0;

    struct ifaddrs *interfaces = NULL;

    if (getifaddrs(&interfaces) < 0) {
        perror("getifaddrs");
        return -1;
    }

    for (struct ifaddrs *ifa = interfaces;
         ifa != NULL;
         ifa = ifa->ifa_next) {

        if (ifa->ifa_addr == NULL ||
            ifa->ifa_addr->sa_family != AF_INET)
            continue;

        if (!(ifa->ifa_flags & IFF_UP) ||
            !(ifa->ifa_flags & IFF_BROADCAST))
            continue;

        if (ifa->ifa_flags & IFF_LOOPBACK)
            continue;

        if (ifa->ifa_broadaddr == NULL)
            continue;

        struct sockaddr_in *broadcast =
            (struct sockaddr_in *)ifa->ifa_broadaddr;

        add_destination(
            destinations,
            &count,
            capacity,
            &broadcast->sin_addr,
            discovery_port
        );
    }

    freeifaddrs(interfaces);

    /* Always include localhost for same-machine testing. */
    struct in_addr loopback;

    if (inet_pton(AF_INET, "127.0.0.1", &loopback) == 1) {
        add_destination(
            destinations,
            &count,
            capacity,
            &loopback,
            discovery_port
        );
    }

    return count;
}

int discover_scheduler(uint16_t discovery_port,
                       char *scheduler_ip,
                       int ip_size,
                       uint16_t *scheduler_port)
{
    if (discovery_port == 0 ||
        scheduler_ip == NULL ||
        ip_size <= 0 ||
        scheduler_port == NULL)
        return -1;

    int sock = socket(AF_INET, SOCK_DGRAM, 0);

    if (sock < 0) {
        perror("socket");
        return -1;
    }

    int broadcast = 1;

    if (setsockopt(
            sock,
            SOL_SOCKET,
            SO_BROADCAST,
            &broadcast,
            sizeof(broadcast)) < 0) {

        perror("setsockopt SO_BROADCAST");
        close(sock);
        return -1;
    }

    struct sockaddr_in destinations[MAX_DISCOVERY_DESTINATIONS];

    int destination_count = collect_destinations(
        discovery_port,
        destinations,
        MAX_DISCOVERY_DESTINATIONS
    );

    if (destination_count <= 0) {
        fprintf(stderr, "[Client] No discovery destinations found.\n");
        close(sock);
        return -1;
    }

    printf("[Client] Found %d discovery destination(s).\n",
           destination_count);

    for (int attempt = 1;
         attempt <= OSN_DISCOVERY_ATTEMPTS;
         attempt++) {

        printf("[Client] Discovery attempt %d/%d...\n",
               attempt,
               OSN_DISCOVERY_ATTEMPTS);

        for (int i = 0; i < destination_count; i++) {

            char destination_ip[INET_ADDRSTRLEN];

            if (inet_ntop(
                    AF_INET,
                    &destinations[i].sin_addr,
                    destination_ip,
                    sizeof(destination_ip)) == NULL)
                continue;

            if (sendto(
                    sock,
                    OSN_DISCOVER_REQ,
                    strlen(OSN_DISCOVER_REQ),
                    0,
                    (struct sockaddr *)&destinations[i],
                    sizeof(destinations[i])) < 0) {

                fprintf(
                    stderr,
                    "[Client] sendto %s failed: %s\n",
                    destination_ip,
                    strerror(errno)
                );
            } else {
                printf(
                    "[Client] Discovery request sent to %s\n",
                    destination_ip
                );
            }
        }

        if (wait_for_response(
                sock,
                scheduler_ip,
                ip_size,
                scheduler_port) == 0) {

            printf(
                "[Client] Scheduler found at %s:%u\n",
                scheduler_ip,
                *scheduler_port
            );

            close(sock);
            return 0;
        }

        printf("[Client] No valid discovery response.\n");
    }

    close(sock);
    return -1;
}
