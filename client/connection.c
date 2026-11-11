#include "connection.h"
#include "../common/net.h"
#include "../common/proto.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>

int connect_to_scheduler(const char *ip, uint16_t port)
{
    if (ip == NULL || port == 0)
        return -1;

    char port_str[6];
    snprintf(port_str, sizeof(port_str), "%u", port);

    struct addrinfo hints;
    struct addrinfo *results = NULL;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    int status = getaddrinfo(ip, port_str, &hints, &results);

    if (status != 0) {
        fprintf(stderr, "getaddrinfo: %s\n",
                gai_strerror(status));
        return -1;
    }

    int sock = -1;

    for (struct addrinfo *p = results; p != NULL; p = p->ai_next) {
        sock = socket(p->ai_family, p->ai_socktype,
                      p->ai_protocol);

        if (sock < 0)
            continue;

#ifdef SO_NOSIGPIPE
        int one = 1;
        setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE,
                   &one, sizeof(one));
#endif

        if (connect(sock, p->ai_addr, p->ai_addrlen) == 0)
            break;

        close(sock);
        sock = -1;
    }

    freeaddrinfo(results);

    if (sock < 0) {
        perror("connect");
        return -1;
    }

    printf("[Client] Connected to scheduler at %s:%u\n",
           ip, port);

    return sock;
}

int client_login(int sock, const char *username)
{
    if (username == NULL ||
        strlen(username) == 0 ||
        strlen(username) >= MAX_USERNAME)
        return -1;

    p_login_t login;
    memset(&login, 0, sizeof(login));

    snprintf(login.username, sizeof(login.username),
             "%s", username);

    if (send_msg(sock, MSG_LOGIN,
                 &login, sizeof(login)) < 0) {
        perror("send login");
        return -1;
    }

    uint32_t type;
    uint32_t len;
    void *payload = NULL;

    if (recv_msg(sock, &type, &payload, &len) < 0) {
        fprintf(stderr, "[Client] Failed to receive login response.\n");
        return -1;
    }

    if (type != MSG_LOGIN_ACK || len < sizeof(p_result_t)) {
        fprintf(stderr, "[Client] Unexpected login response.\n");
        free(payload);
        return -1;
    }

    p_result_t result;
    memcpy(&result, payload, sizeof(result));

    if (result.result != RES_OK) {
        fprintf(stderr, "[Client] Login rejected.");

        size_t text_len = len - sizeof(p_result_t);
        if (text_len > 0) {
            fprintf(stderr, " ");
            fwrite((char *)payload + sizeof(p_result_t),
                   1, text_len, stderr);
        }

        fprintf(stderr, "\n");
        free(payload);
        return -1;
    }

    free(payload);

    printf("[Client] Login successful. Welcome, %s!\n",
           username);

    return 0;
}
