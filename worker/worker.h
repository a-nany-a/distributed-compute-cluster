#ifndef WORKER_H
#define WORKER_H

#include <stdint.h>

#define DEFAULT_DISCOVERY_PORT 9999

typedef struct {
    char *scheduler_ip;
    uint16_t scheduler_port;

    unsigned int cores;
    uint64_t ram_mb;
    unsigned int gpu;

    uint16_t discovery_port;

} worker_config_t;

#endif
