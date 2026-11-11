#ifndef CLIENT_CONNECTION_H
#define CLIENT_CONNECTION_H

#include <stdint.h>

int connect_to_scheduler(const char *ip, uint16_t port);
int client_login(int sock, const char *username);

#endif
