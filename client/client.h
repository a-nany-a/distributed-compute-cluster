#ifndef CLIENT_H
#define CLIENT_H

#include <stdbool.h>
#include <stdint.h>

#define MAX_USERNAME 31
#define DEFAULT_DISCOVERY_PORT 9999
#define MAX_INPUT 4096

typedef struct {
    char scheduler_ip[64];
    uint16_t scheduler_port;

    uint16_t discovery_port;

    char username[MAX_USERNAME + 1];

    bool has_fallback;
    bool username_provided;
} ClientConfig;

int parse_arguments(int argc, char *argv[], ClientConfig *config);

int validate_username(const char *username);

int obtain_username(ClientConfig *config);

#endif
