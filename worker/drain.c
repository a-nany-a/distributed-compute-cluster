#define _POSIX_C_SOURCE 200809L

#include "worker.h"
#include "../common/net.h"
#include "../common/proto.h"
#include "../common/log.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

static volatile sig_atomic_t drain_requested = 0;

static void handle_sigint(int sig)
{
    (void)sig;

    drain_requested = 1;
}

int worker_init_drain(void)
{
    struct sigaction action = {0};

    action.sa_handler = handle_sigint;

    sigemptyset(&action.sa_mask);

    return sigaction(SIGINT, &action, NULL);
}

bool worker_drain_requested(void)
{
    return drain_requested != 0;
}

int worker_read_drain_command(void)
{
    static char command[128];
    static size_t used = 0;
    static bool overflow = false;

    char buffer[128];

    ssize_t n = read(
        STDIN_FILENO,
        buffer,
        sizeof(buffer)
    );

    if (n < 0) {
        if (errno == EINTR)
            return 0;

        return -1;
    }

    if (n == 0)
        return 1;

    for (ssize_t i = 0; i < n; i++) {

        if (buffer[i] == '\n') {
            command[used] = '\0';

            if (!overflow &&
                strcmp(command, "drain") == 0) {
                drain_requested = 1;
            }

            used = 0;
            overflow = false;

        } else if (used < sizeof(command) - 1) {
            command[used++] = buffer[i];
        } else {
            overflow = true;
        }
    }

    return 0;
}

int worker_begin_drain(
    worker_connection_t *conn
)
{
    if (conn->draining)
        return 0;

    if (send_msg(conn->fd, MSG_DRAIN, NULL, 0) < 0) {
        return -1;
    }

    conn->draining = true;
    char tag[32];

    snprintf(tag, sizeof(tag), "WORKER %d", conn->worker_id);
    log_line(tag, "Draining initiated locally.");

    return 0;
}