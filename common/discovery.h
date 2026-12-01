#ifndef CLIENT_DISCOVERY_H
#define CLIENT_DISCOVERY_H

#include <stdint.h>

int discover_scheduler(uint16_t discovery_port, char *scheduler_ip, int ip_size, uint16_t *scheduler_port,const char *tag);

#endif