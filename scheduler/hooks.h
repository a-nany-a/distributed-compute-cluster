/*
 * scheduler/hooks.h
 *
 * Functions inside the scheduler that TEAMMATES own.
 * The stub files implementing these are committed once by you;
 * after that only the owner edits each file.
 *
 * Every message handler has the same shape:
 *   void handle_x(conn_t *c, const uint8_t *p, uint32_t len);
 * p is NUL-terminated (extra byte, not counted in len). Copy structs
 * out with memcpy and check len >= sizeof(struct) first.
 */
#ifndef SCHED_HOOKS_H
#define SCHED_HOOKS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "types.h"
#include "proto.h"
#include "conn.h"

/* ---- sched_discovery.c (B) : UDP responder, Sec 2C ---- */
int  discovery_open(uint16_t udp_port);                 /* fd or -1      */
void discovery_handle(int fd, uint16_t tcp_port);       /* fd readable   */

/* ---- client_handlers.c (B) : Sec 3, 5C ---- */
void handle_nodes(conn_t *c, const uint8_t *p, uint32_t len);
void handle_status(conn_t *c, const uint8_t *p, uint32_t len);
void handle_cancel(conn_t *c, const uint8_t *p, uint32_t len);

/* ---- logstore.c (B) : Sec 6 ---- */
void handle_job_output(conn_t *c, const uint8_t *p, uint32_t len);  /* from worker */
void handle_logs(conn_t *c, const uint8_t *p, uint32_t len);
void handle_logs_follow(conn_t *c, const uint8_t *p, uint32_t len);
void handle_logs_unfollow(conn_t *c, const uint8_t *p, uint32_t len);
void logstore_job_finished(job_t *j);     /* send LOG_END to followers  */
void logstore_drop_conn(conn_t *c);       /* client disconnected        */

/* ---- choose.c (B, then A adds cache criteria) : Sec 4D, 13 ---- */
worker_t *choose_worker(job_t *j, worker_t **cands, int n);

/* ---- deps.c (B) : Sec 8 ---- */
/* Resolve j->spec.depends_on into j->deps. Return 0 ok, -1 bad dep (err filled).
 * Sets j->state = JOB_WAITING if any dependency is not yet COMPLETED. */
int  deps_on_submit(job_t *j, char *err, size_t errlen);
void deps_check_waiting(job_t *j);        /* resolve an already-terminal dependency */
void on_job_terminal(job_t *j);           /* cascade / release waiters  */

/* ---- quota.c (B) : Sec 11 ---- */
void quota_pass_begin(void);              /* reset once-per-pass logging */
bool quota_should_skip(job_t *j);

/* ---- cron.c (B) : Sec 12 ---- */
/* Shared admission in jobs.c so cron runs also work without a client socket. */
result_t job_enqueue_new(const job_spec_t *spec, const char *user, int owner_conn,
                         int32_t cron_id, int32_t cron_run, job_t **out,
                         char *reason, size_t reason_size);
void cron_on_submit(conn_t *c, const job_spec_t *spec);  /* -every given */
void cron_tick(void);                                    /* once/second */
void handle_crons(conn_t *c, const uint8_t *p, uint32_t len);
void handle_cancel_cron(conn_t *c, const uint8_t *p, uint32_t len);

/* ---- cache_track.c (A) : Sec 13 ---- */
void cache_prepare_job(job_t *j);         /* at submit: hash file or mark PATH cmd */
void send_binary_or_cached(job_t *j, worker_t *w);
void handle_cache_inventory(conn_t *c, const uint8_t *p, uint32_t len);
void handle_cache_miss(conn_t *c, const uint8_t *p, uint32_t len);

#endif /* SCHED_HOOKS_H */