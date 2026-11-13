#include "client.h"
#include "connection.h"
#include "discovery.h"
#include "commands.h"

#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>

static int parse_port(const char *str, uint16_t *port)
{
    char *end;
    errno = 0;

    long value = strtol(str, &end, 10);

    if (errno != 0 || *str == '\0' || *end != '\0' ||
        value < 1 || value > 65535) {
        return -1;
    }

    *port = (uint16_t)value;
    return 0;
}

int validate_username(const char *username)
{
    size_t len = strlen(username);

    if (len < 1 || len > MAX_USERNAME - 1)
        return 0;

    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)username[i];

        if (!isalnum(c) && c != '_' && c != '-' && c != '.')
            return 0;
    }

    return 1;
}

int parse_arguments(int argc, char *argv[], ClientConfig *config)
{
    memset(config, 0, sizeof(*config));

    config->discovery_port = DEFAULT_DISCOVERY_PORT;

    int i = 1;

    /* Optional fallback scheduler IP and port. */
    if (i < argc && argv[i][0] != '-') {
        if (i + 1 >= argc) {
            fprintf(stderr, "Missing scheduler port\n");
            return -1;
        }

        if (strlen(argv[i]) >= sizeof(config->scheduler_ip)) {
            fprintf(stderr, "Scheduler IP too long\n");
            return -1;
        }

        strcpy(config->scheduler_ip, argv[i]);

        if (parse_port(argv[i + 1],
                       &config->scheduler_port) < 0) {
            fprintf(stderr, "Invalid scheduler port\n");
            return -1;
        }

        config->has_fallback = true;
        i += 2;
    }

    while (i < argc) {
        if (strcmp(argv[i], "-user") == 0) {
            if (i + 1 >= argc || config->username_provided) {
                fprintf(stderr, "Invalid -user argument\n");
                return -1;
            }

            if (!validate_username(argv[i + 1])) {
                fprintf(stderr, "Invalid username\n");
                return -1;
            }

            strcpy(config->username, argv[i + 1]);
            config->username_provided = true;
            i += 2;
        }
        else if (strcmp(argv[i], "-discovery-port") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing discovery port\n");
                return -1;
            }

            if (parse_port(argv[i + 1],
                           &config->discovery_port) < 0) {
                fprintf(stderr, "Invalid discovery port\n");
                return -1;
            }

            i += 2;
        }
        else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return -1;
        }
    }

    return 0;
}

int obtain_username(ClientConfig *config)
{
    if (config->username_provided)
        return 0;

    char input[256];

    while (1) {
        printf("Username: ");
        fflush(stdout);

        if (fgets(input, sizeof(input), stdin) == NULL)
            return -1;

        input[strcspn(input, "\n")] = '\0';

        if (validate_username(input)) {
            strcpy(config->username, input);
            return 0;
        }

        printf("Invalid username. Try again.\n");
    }
}

int main(int argc, char *argv[])
{
    ClientConfig config;

    /* 1. Parse command-line arguments. */
    if (parse_arguments(argc, argv, &config) < 0) {
        fprintf(stderr,
            "Usage: ./client [scheduler_ip scheduler_port] "
            "[-user username] [-discovery-port port]\n");
        return 1;
    }

    /* 2. Obtain username. */
    if (obtain_username(&config) < 0) {
        fprintf(stderr, "Failed to obtain username\n");
        return 1;
    }

    /* 3. Discover scheduler or use fallback. */
    char discovered_ip[64];
    uint16_t discovered_port;

    printf("[Client] Looking for scheduler via UDP discovery "
           "(port %u)...\n", config.discovery_port);

    if (discover_scheduler(config.discovery_port,
                           discovered_ip,
                           sizeof(discovered_ip),
                           &discovered_port) == 0) {

        snprintf(config.scheduler_ip,
                 sizeof(config.scheduler_ip),
                 "%s", discovered_ip);

        config.scheduler_port = discovered_port;
        config.has_fallback = true;
    }
    else if (config.has_fallback) {
        printf("[Client] No discovery reply, using fallback "
               "%s:%u\n",
               config.scheduler_ip,
               config.scheduler_port);
    }
    else {
        fprintf(stderr,
                "[Client] Discovery failed. "
                "No fallback address provided.\n");
        return 1;
    }

    /* 4. Establish TCP connection. */
    int sock = connect_to_scheduler(
        config.scheduler_ip,
        config.scheduler_port
    );

    if (sock < 0) {
        fprintf(stderr,
                "[Client] Could not connect to scheduler.\n");
        return 1;
    }

    /* 5. Login. */
    if (client_login(sock, config.username) < 0) {
        close(sock);
        return 1;
    }

    printf("Logged in as %s.\n", config.username);

    /* 6. Start interactive command loop. */
    printf("[Client] Ready for commands.\n");

    int result = run_command_loop(sock);

    /* 7. Close connection. */
    close(sock);

    return result < 0 ? 1 : 0;
}
