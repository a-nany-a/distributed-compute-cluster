/*
 * scheduler/server.c
 *
 * Single-threaded poll() event loop (Sec 4A).
 *
 * One iteration:
 *   1. poll() on: TCP listener, UDP discovery fd, every connection
 *   2. accept new connections, answer discovery, read + dispatch messages
 *   3. if anything relevant happened -> one scheduling pass
 *   4. once per second -> heartbeat check, cron tick, scheduling pass
 *   5. close connections marked as closing
 *
 * Handlers never block and never call sched_pass() directly; they call
 * sched_request(). So status/nodes are never stuck behind scheduling.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

static bool g_pass_requested = false;

void sched_request(void)
{
    g_pass_requested = true;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* Login (small enough to live here)                                   */
/* ------------------------------------------------------------------ */
static bool valid_username(const char *u)
{
    size_t n = strlen(u);
    if (n < 1 || n > MAX_USERNAME - 1)
        return false;
    for (size_t i = 0; i < n; i++) {
        char ch = u[i];
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                  (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.';
        if (!ok)
            return false;
    }
    return true;
}

static void handle_login(conn_t *c, const uint8_t *p, uint32_t len)
{
    p_login_t lg;
    memset(&lg, 0, sizeof(lg));
    memcpy(&lg, p, len < sizeof(lg) ? len : sizeof(lg));
    lg.username[MAX_USERNAME - 1] = '\0';

    if (!valid_username(lg.username)) {
        conn_send_result(c, MSG_LOGIN_ACK, RES_BAD_ARGS, "Invalid username");
        return;   /* stays CONN_UNKNOWN; client may try again */
    }
    c->kind = CONN_CLIENT;
    snprintf(c->user, sizeof(c->user), "%s", lg.username);
    conn_send_result(c, MSG_LOGIN_ACK, RES_OK, "Logged in as %s.", c->user);
    log_line("SCHEDULER", "Client '%s' logged in from %s", c->user, c->addr);
}

/* ------------------------------------------------------------------ */
/* Dispatch: one case per message type. Nobody adds cases later.       */
/* ------------------------------------------------------------------ */
static bool is_worker_msg(uint32_t t) { return t >= 100 && t < 200; }
static bool is_client_msg(uint32_t t) { return t >= 200 && t < 300; }

static void dispatch(conn_t *c, uint32_t type, const uint8_t *p, uint32_t len)
{
    /* The first message decides what this connection is. */
    if (c->kind == CONN_UNKNOWN && type != MSG_LOGIN && type != MSG_REGISTER) {
        log_line("SCHEDULER", "Connection %s sent type %u before LOGIN/REGISTER, closing",
                 c->addr, type);
        conn_mark_closing(c);
        return;
    }
    if ((c->kind == CONN_WORKER && !is_worker_msg(type)) ||
        (c->kind == CONN_CLIENT && !is_client_msg(type))) {
        log_line("SCHEDULER", "Connection %s sent unexpected type %u, ignored",
                 c->addr, type);
        return;
    }

    switch (type) {
    /* ---- Worker -> Scheduler ---- */
    case MSG_REGISTER:        handle_register(c, p, len);         break; /* you */
    case MSG_HEARTBEAT:       handle_heartbeat(c, p, len);        break; /* you */
    case MSG_JOB_DONE:        handle_job_done(c, p, len);         break; /* you */
    case MSG_DRAIN:           handle_drain(c, p, len);            break; /* you */
    case MSG_CHECKPOINT_DATA: handle_checkpoint(c, p, len);       break; /* you */
    case MSG_JOB_OUTPUT:      handle_job_output(c, p, len);       break; /* B   */
    case MSG_CACHE_INVENTORY: handle_cache_inventory(c, p, len);  break; /* A   */
    case MSG_CACHE_MISS:      handle_cache_miss(c, p, len);       break; /* A   */

    /* ---- Client -> Scheduler ---- */
    case MSG_LOGIN:           handle_login(c, p, len);            break; /* you */
    case MSG_SUBMIT:          handle_submit(c, p, len);           break; /* you */
    case MSG_MIGRATE:         handle_migrate(c, p, len);          break; /* you */
    case MSG_NODES:           handle_nodes(c, p, len);            break; /* B   */
    case MSG_STATUS:          handle_status(c, p, len);           break; /* B   */
    case MSG_CANCEL:          handle_cancel(c, p, len);           break; /* B   */
    case MSG_LOGS:            handle_logs(c, p, len);             break; /* B   */
    case MSG_LOGS_FOLLOW:     handle_logs_follow(c, p, len);      break; /* B   */
    case MSG_LOGS_UNFOLLOW:   handle_logs_unfollow(c, p, len);    break; /* B   */
    case MSG_CRONS:           handle_crons(c, p, len);            break; /* B   */
    case MSG_CANCEL_CRON:     handle_cancel_cron(c, p, len);      break; /* B   */

    /* ---- Scheduler -> peer only; receiving one is a bug ---- */
    case MSG_REGISTER_ACK: case MSG_JOB_ASSIGN: case MSG_BINARY_DATA:
    case MSG_BINARY_CACHED: case MSG_KILL_JOB: case MSG_MIGRATE_JOB:
    case MSG_LOGIN_ACK: case MSG_SUBMIT_RESP: case MSG_LOG_CHUNK:
    case MSG_LOG_END: case MSG_REPLY: case MSG_EVENT: case MSG_ERROR:
    default:
        log_line("SCHEDULER", "Unexpected message type %u from %s", type, c->addr);
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Connections                                                          */
/* ------------------------------------------------------------------ */
static void accept_all(void)
{
    for (;;) {
        struct sockaddr_in a;
        socklen_t alen = sizeof(a);
        int fd = accept(g_cfg.listen_fd, (struct sockaddr *)&a, &alen);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
            return;  /* EAGAIN (listener is non-blocking) or a real error */
        }
        char addr[64];
        snprintf(addr, sizeof(addr), "%s:%u", inet_ntoa(a.sin_addr), ntohs(a.sin_port));
        if (!conn_new(fd, addr)) {
            log_line("SCHEDULER", "Too many connections, rejecting %s", addr);
            close(fd);
        }
    }
}

static void on_disconnect(conn_t *c)
{
    if (c->kind == CONN_WORKER)
        workers_on_disconnect(c);
    else if (c->kind == CONN_CLIENT) {
        logstore_drop_conn(c);
        log_line("SCHEDULER", "Client '%s' disconnected", c->user);
    }
    conn_free(c);
}

static void read_and_dispatch(conn_t *c)
{
    int rc = conn_read(c);

    /* Process every complete message, even if the peer has just closed. */
    uint32_t type, len;
    uint8_t *payload;
    int got;
    while (!c->closing && (got = conn_next_msg(c, &type, &payload, &len)) == 1) {
        dispatch(c, type, payload, len);
        free(payload);
    }
    if (!c->closing && got < 0) {
        log_line("SCHEDULER", "Protocol error from %s, closing", c->addr);
        conn_mark_closing(c);
    }
    if (rc < 0)
        conn_mark_closing(c);
}

/* ------------------------------------------------------------------ */
/* Main loop                                                            */
/* ------------------------------------------------------------------ */
static void scheduler_tick(void)
{
    heartbeat_check();
    cron_tick();
    sched_pass();
}

void server_run(void)
{
    struct pollfd pfds[MAX_CONNS + 2];
    int           owner[MAX_CONNS + 2];    /* conn index, or -1 / -2 */
    int64_t       next_tick = now_ms() + 1000;

    for (;;) {
        int n = 0;
        pfds[n] = (struct pollfd){ g_cfg.listen_fd, POLLIN, 0 }; owner[n++] = -1;
        if (g_cfg.disc_fd >= 0) {
            pfds[n] = (struct pollfd){ g_cfg.disc_fd, POLLIN, 0 }; owner[n++] = -2;
        }
        for (int i = 0; i < MAX_CONNS; i++) {
            conn_t *c = &g_conns[i];
            if (!c->in_use || c->closing)
                continue;
            short ev = POLLIN;
            if (c->out_len > 0)
                ev |= POLLOUT;
            pfds[n] = (struct pollfd){ c->fd, ev, 0 };
            owner[n++] = i;
        }

        int64_t wait = next_tick - now_ms();
        if (wait < 0)
            wait = 0;

        int r = poll(pfds, (nfds_t)n, (int)wait);
        if (r < 0 && errno != EINTR) {
            perror("poll");
            exit(1);
        }

        for (int k = 0; r > 0 && k < n; k++) {
            short re = pfds[k].revents;
            if (!re)
                continue;
            if (owner[k] == -1) {
                accept_all();
            } else if (owner[k] == -2) {
                discovery_handle(g_cfg.disc_fd, g_cfg.tcp_port);
            } else {
                conn_t *c = &g_conns[owner[k]];
                if (!c->in_use || c->closing)
                    continue;
                if (re & (POLLIN | POLLHUP | POLLERR))
                    read_and_dispatch(c);
                if (!c->closing && (re & POLLOUT))
                    conn_flush(c);
            }
        }

        if (g_pass_requested) {
            g_pass_requested = false;
            sched_pass();
        }

        if (now_ms() >= next_tick) {
            scheduler_tick();
            next_tick += 1000;
            if (next_tick < now_ms())          /* fell far behind: resync */
                next_tick = now_ms() + 1000;
        }

        for (int i = 0; i < MAX_CONNS; i++)
            if (g_conns[i].in_use && g_conns[i].closing)
                on_disconnect(&g_conns[i]);
    }
}
