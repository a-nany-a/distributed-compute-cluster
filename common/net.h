#ifndef OSN_NET_H
#define OSN_NET_H

#include <stdint.h>

/*
 * Sends one complete framed message.
 * Returns 0 on success, -1 on failure.
 */
int send_msg(int fd, uint32_t type,
             const void *payload, uint32_t len);

/*
 * Receives one complete framed message.
 * Allocates the payload; caller must free(*payload).
 * For an empty payload, *payload is NULL.
 * Returns 0 on success, -1 on failure.
 */
int recv_msg(int fd, uint32_t *type,
             void **payload, uint32_t *len);

#endif
