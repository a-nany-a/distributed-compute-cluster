/*
 * scheduler/sched_discovery.c  -- OWNER: B (Sec 2C)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

int discovery_open(uint16_t udp_port)
{
    (void)udp_port;
    return -1;   /* TODO: UDP socket, SO_REUSEADDR + SO_REUSEPORT, bind */
}

void discovery_handle(int fd, uint16_t tcp_port)
{
    (void)fd; (void)tcp_port;   /* TODO: recvfrom "OSN_DISCOVER", reply */
}
