/*
 * scheduler/main.c
 *
 * ./scheduler <port> <FIFO|PRIORITY> [-discovery-port <port>]
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

sched_config_t g_cfg = { .disc_fd = -1, .listen_fd = -1 };

static void usage(const char *prog)
{
    fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", prog);
    exit(1);
}

static int parse_port(const char *s, uint16_t *out)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < 1 || v > 65535)
        return -1;
    *out = (uint16_t)v;
    return 0;
}

static int open_listener(uint16_t port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 64) < 0) {
        close(fd);
        return -1;
    }
    /* Non-blocking so the event loop can accept() until EAGAIN. */
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

int main(int argc, char **argv)
{
    if (argc < 3)
        usage(argv[0]);

    if (parse_port(argv[1], &g_cfg.tcp_port) < 0)
        usage(argv[0]);

    if (strcmp(argv[2], "FIFO") == 0)
        g_cfg.algo = ALGO_FIFO;
    else if (strcmp(argv[2], "PRIORITY") == 0)
        g_cfg.algo = ALGO_PRIORITY;
    else
        usage(argv[0]);

    g_cfg.disc_port = OSN_DISCOVERY_PORT_DEFAULT;
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "-discovery-port") == 0 && i + 1 < argc) {
            if (parse_port(argv[++i], &g_cfg.disc_port) < 0)
                usage(argv[0]);
        } else {
            usage(argv[0]);
        }
    }

    /* A peer closing mid-send must not kill the scheduler. */
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    g_cfg.listen_fd = open_listener(g_cfg.tcp_port);
    if (g_cfg.listen_fd < 0) {
        perror("scheduler: cannot listen on TCP port");
        return 1;
    }

    log_line("SCHEDULER", "Started on port %u. Algorithm: %s",
             g_cfg.tcp_port, g_cfg.algo == ALGO_FIFO ? "FIFO" : "PRIORITY");

    g_cfg.disc_fd = discovery_open(g_cfg.disc_port);
    if (g_cfg.disc_fd >= 0)
        log_line("SCHEDULER", "Discovery responder listening on UDP port %u.",
                 g_cfg.disc_port);
    else
        log_line("SCHEDULER", "Discovery responder unavailable on UDP port %u.",
                 g_cfg.disc_port);

    log_line("SCHEDULER", "Listening for incoming connections...");

    server_run();
    return 0;
}
