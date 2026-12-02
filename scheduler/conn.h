/*
 * scheduler/conn.h
 *
 * Non-blocking connections for the scheduler's poll() loop.
 * Uses the same framing as common/net.c (8-byte header, type and len in
 * network byte order, then payload), but never blocks: bytes are
 * buffered until a whole message has arrived, and outgoing data is
 * queued and flushed when the socket is writable.
 */
#ifndef SCHED_CONN_H
#define SCHED_CONN_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "types.h"
#include "proto.h"

#define MAX_CONNS        256
#define CONN_OUT_LIMIT   (MAX_PAYLOAD + 8u * 1024u * 1024u)  // largest message + room for others

typedef enum {
    CONN_UNKNOWN = 0,   /* nothing received yet                  */
    CONN_CLIENT,        /* sent MSG_LOGIN                         */
    CONN_WORKER         /* sent MSG_REGISTER                      */
} conn_kind_t;

typedef struct conn {
    bool        in_use;
    bool        closing;            /* closed at end of loop iteration */
    int         fd;
    conn_kind_t kind;
    char        addr[64];           /* "ip:port" of peer               */
    char        user[MAX_USERNAME]; /* CONN_CLIENT                     */
    int32_t     worker_id;          /* CONN_WORKER, 0 otherwise        */

    uint8_t    *in;  size_t in_len,  in_cap;
    uint8_t    *out; size_t out_len, out_cap;

    bool        backlogged;         // last flush could not send everything
    int64_t     last_progress_ms;   // when a backlog last drained further (peer is alive)
} conn_t;

extern conn_t g_conns[MAX_CONNS];

conn_t *conn_new(int fd, const char *addr);
void    conn_mark_closing(conn_t *c);
void    conn_free(conn_t *c);            /* only server.c calls this   */
int     conn_index(const conn_t *c);

/* Read everything available. 0 = ok, -1 = peer closed or error. */
int     conn_read(conn_t *c);

/*
 * Pull one complete message out of the input buffer.
 * Returns 1 and sets *type, *payload (malloc'd, NUL-terminated for
 * convenience, caller frees) and *len; 0 if more bytes are needed;
 * -1 on a protocol error.
 */
int     conn_next_msg(conn_t *c, uint32_t *type, uint8_t **payload, uint32_t *len);

/* Queue a message. 0 = ok, -1 = connection is being dropped. */
int     conn_send(conn_t *c, uint32_t type, const void *p, uint32_t len);
int     conn_send2(conn_t *c, uint32_t type, const void *p1, uint32_t l1,
                   const void *p2, uint32_t l2);
int     conn_flush(conn_t *c);

/* Helpers for text messages. */
int     conn_send_text(conn_t *c, uint32_t type, const char *fmt, ...)
            __attribute__((format(printf, 3, 4)));
int     conn_send_result(conn_t *c, uint32_t type, result_t res, const char *fmt, ...)
            __attribute__((format(printf, 4, 5)));

/* Send an [Event] line to every client logged in as `user`
 * (handles reconnects and two clients sharing a name). */
void    notify_user(const char *user, const char *fmt, ...)
            __attribute__((format(printf, 2, 3)));

#endif /* SCHED_CONN_H */