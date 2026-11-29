/*
 * scheduler/sched.h
 *
 * Scheduler-wide state and the functions in YOUR files.
 * Teammates' files may read this but don't edit it.
 * Their functions are declared in hooks.h.
 */
#ifndef SCHED_H
#define SCHED_H

#include <stdint.h>
#include <stdbool.h>
#include "types.h"
#include "proto.h"
#include "conn.h"

#define MAX_JOBS      8192   // job records kept (all states)
#define MAX_WORKERS   256    // worker records kept (DEAD ones too)

// ---- Global state (defined in main.c / jobs.c / workers.c) ----
typedef struct {
    uint16_t     tcp_port;
    uint16_t     disc_port;
    sched_algo_t algo;
    int          listen_fd;
    int          disc_fd;      // -1 if discovery is not available
} sched_config_t;

extern sched_config_t g_cfg;

extern job_t   *g_jobs[MAX_JOBS + 1];   // indexed by job id, NULL if unused
extern int32_t  g_last_job_id;

extern worker_t g_workers[MAX_WORKERS];
extern int      g_nworkers;

// ---- server.c ----
void server_run(void);
void sched_request(void);      // "something changed, run a pass soon"

// ---- workers.c ----
worker_t *worker_by_id(int32_t id);
void handle_register(conn_t *c, const uint8_t *p, uint32_t len);
void handle_drain(conn_t *c, const uint8_t *p, uint32_t len);
void workers_on_disconnect(conn_t *c);
void worker_set_state(worker_t *w, worker_state_t s, const char *why);

// ---- heartbeat.c ----
void handle_heartbeat(conn_t *c, const uint8_t *p, uint32_t len);
void heartbeat_check(void);              // once per second
void worker_declare_dead(worker_t *w, const char *why);
void worker_mark_suspected(worker_t *w, const char *why);          // + warns its users
void notify_worker_users(const worker_t *w, const char *msg);      // one event per user

// ---- jobs.c ----
job_t *job_by_id(int32_t id);
void handle_submit(conn_t *c, const uint8_t *p, uint32_t len);
void handle_job_done(conn_t *c, const uint8_t *p, uint32_t len);
void job_set_state(job_t *j, job_state_t s);
bool job_release_from_worker(job_t *j);           // give resources back, once
void job_requeue(job_t *j);                       // back to QUEUED, never dropped
void job_finish(job_t *j, job_state_t final_state, const char *event_fmt, ...)
        __attribute__((format(printf, 3, 4)));    // terminal state + event + hooks
int  job_send_kill(job_t *j, kill_reason_t why, const char *requested_by);

// ---- queue.c ----
int  queue_push(job_t *j, bool force);   // force: rescue/preempt/migrate
void queue_remove(job_t *j);
int  queue_count(void);
int  queue_snapshot(job_t **out, int max);

// ---- sched_pass.c ----
void sched_pass(void);

// ---- preempt.c ----
bool preempt_hold(job_t *j);             // true: skip this job for now
bool try_preempt(job_t *j);              // prio-1 job found no worker

// ---- migrate.c ----
void handle_migrate(conn_t *c, const uint8_t *p, uint32_t len);
void handle_checkpoint(conn_t *c, const uint8_t *p, uint32_t len);
void job_checkpoint_summary(const job_t *j, char *buf, size_t n);  // for status

#endif // SCHED_H