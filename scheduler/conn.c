/*
 * scheduler/conn.c
 *
 * Buffered, non-blocking message I/O for the scheduler.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "conn.h"
#include "log.h"

conn_t g_conns[MAX_CONNS];

static int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* Grow *buf so it can hold `need` bytes. */
static int reserve(uint8_t **buf, size_t *cap, size_t need)
{
    if (need <= *cap)
        return 0;
    size_t ncap = *cap ? *cap : 4096;
    while (ncap < need)
        ncap *= 2;
    uint8_t *nb = realloc(*buf, ncap);
    if (!nb)
        return -1;
    *buf = nb;
    *cap = ncap;
    return 0;
}

conn_t *conn_new(int fd, const char *addr)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        conn_t *c = &g_conns[i];
        if (c->in_use)
            continue;
        if (set_nonblocking(fd) < 0)
            return NULL;
        memset(c, 0, sizeof(*c));
        c->in_use = true;
        c->fd = fd;
        c->kind = CONN_UNKNOWN;
        snprintf(c->addr, sizeof(c->addr), "%s", addr);
        return c;
    }
    return NULL;
}

int conn_index(const conn_t *c)
{
    return (int)(c - g_conns);
}

void conn_mark_closing(conn_t *c)
{
    c->closing = true;
}

void conn_free(conn_t *c)
{
    if (!c->in_use)
        return;
    close(c->fd);
    free(c->in);
    free(c->out);
    memset(c, 0, sizeof(*c));
}

int conn_read(conn_t *c)
{
    for (;;) {
        if (reserve(&c->in, &c->in_cap, c->in_len + 4096) < 0)
            return -1;
        ssize_t n = recv(c->fd, c->in + c->in_len, c->in_cap - c->in_len, 0);
        if (n > 0) {
            c->in_len += (size_t)n;
            continue;
        }
        if (n == 0)
            return -1;                        /* orderly close */
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;                         /* drained for now */
        return -1;
    }
}

int conn_next_msg(conn_t *c, uint32_t *type, uint8_t **payload, uint32_t *len)
{
    if (c->in_len < sizeof(msg_hdr_t))
        return 0;

    msg_hdr_t h;
    memcpy(&h, c->in, sizeof(h));
    uint32_t t = ntohl(h.type);
    uint32_t l = ntohl(h.len);
    if (l > MAX_PAYLOAD)
        return -1;
    if (c->in_len < sizeof(h) + l)
        return 0;

    uint8_t *p = malloc((size_t)l + 1);
    if (!p)
        return -1;
    memcpy(p, c->in + sizeof(h), l);
    p[l] = '\0';

    size_t used = sizeof(h) + l;
    memmove(c->in, c->in + used, c->in_len - used);
    c->in_len -= used;

    *type = t;
    *payload = p;
    *len = l;
    return 1;
}

static int append_out(conn_t *c, const void *p, size_t n)
{
    if (n == 0)
        return 0;
    if (c->out_len + n > CONN_OUT_LIMIT ||
        reserve(&c->out, &c->out_cap, c->out_len + n) < 0) {
        log_line("SCHEDULER", "Dropping connection %s (output backlog)", c->addr);
        conn_mark_closing(c);
        return -1;
    }
    memcpy(c->out + c->out_len, p, n);
    c->out_len += n;
    return 0;
}

int conn_send2(conn_t *c, uint32_t type, const void *p1, uint32_t l1,
               const void *p2, uint32_t l2)
{
    if (!c || !c->in_use || c->closing)
        return -1;
    msg_hdr_t h = { htonl(type), htonl(l1 + l2) };
    if (append_out(c, &h, sizeof(h)) < 0 ||
        append_out(c, p1, l1) < 0 ||
        append_out(c, p2, l2) < 0)
        return -1;
    return conn_flush(c);
}

int conn_send(conn_t *c, uint32_t type, const void *p, uint32_t len)
{
    return conn_send2(c, type, p, len, NULL, 0);
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int conn_flush(conn_t *c)
{
    size_t off = 0;
    bool full = false;
    while (off < c->out_len) {
        ssize_t n = send(c->fd, c->out + off, c->out_len - off, 0);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            full = true;
            break;                            // rest goes out on POLLOUT
        }
        conn_mark_closing(c);
        return -1;
    }
    /*
     * A backlog that keeps draining means the peer is reading our data,
     * so it is alive even if its heartbeats are delayed (e.g. while it
     * receives a large executable). heartbeat.c uses this time.
     */
    if (off > 0 && (full || c->backlogged))
        c->last_progress_ms = mono_ms();
    c->backlogged = full;
    memmove(c->out, c->out + off, c->out_len - off);
    c->out_len -= off;
    return 0;
}

int conn_send_text(conn_t *c, uint32_t type, const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return -1;
    if ((size_t)n >= sizeof(buf))
        n = sizeof(buf) - 1;
    return conn_send(c, type, buf, (uint32_t)n);
}

int conn_send_result(conn_t *c, uint32_t type, result_t res, const char *fmt, ...)
{
    char buf[8192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        n = 0;
    if ((size_t)n >= sizeof(buf))
        n = sizeof(buf) - 1;
    p_result_t r = { (int32_t)res };
    return conn_send2(c, type, &r, sizeof(r), buf, (uint32_t)n);
}

void notify_user(const char *user, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= sizeof(buf))
        n = sizeof(buf) - 1;

    for (int i = 0; i < MAX_CONNS; i++) {
        conn_t *c = &g_conns[i];
        if (c->in_use && !c->closing && c->kind == CONN_CLIENT &&
            strcmp(c->user, user) == 0)
            conn_send(c, MSG_EVENT, buf, (uint32_t)n);
    }
}