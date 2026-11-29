/*
 * scheduler/workers.c
 *
 * Worker table: registration, IDs from 1001, state changes, drain,
 * disconnect. DEAD workers stay in the table so `nodes` still lists them.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

worker_t g_workers[MAX_WORKERS];
int      g_nworkers = 0;
static int32_t g_next_worker_id = FIRST_WORKER_ID;

worker_t *worker_by_id(int32_t id)
{
    for (int i = 0; i < g_nworkers; i++)
        if (g_workers[i].id == id)
            return &g_workers[i];
    return NULL;
}

void worker_set_state(worker_t *w, worker_state_t s, const char *why)
{
    if (w->state == s)
        return;
    log_line("SCHEDULER", "Worker %d %s -> %s%s%s%s",
             w->id, worker_state_str(w->state), worker_state_str(s),
             why ? " (" : "", why ? why : "", why ? ")" : "");
    w->state = s;
}

void handle_register(conn_t *c, const uint8_t *p, uint32_t len)
{
    if (c->kind != CONN_UNKNOWN) {
        log_line("SCHEDULER", "Duplicate REGISTER from %s ignored", c->addr);
        return;
    }
    if (len < sizeof(p_register_t)) {
        conn_send_result(c, MSG_ERROR, RES_BAD_ARGS, "Malformed REGISTER");
        conn_mark_closing(c);
        return;
    }
    p_register_t r;
    memcpy(&r, p, sizeof(r));
    r.hostname[MAX_HOSTNAME - 1] = '\0';

    if (r.cores <= 0 || r.ram_mb <= 0 || r.gpu < 0) {
        conn_send_result(c, MSG_ERROR, RES_BAD_ARGS, "Invalid capacity");
        conn_mark_closing(c);
        return;
    }
    if (g_nworkers >= MAX_WORKERS) {
        conn_send_result(c, MSG_ERROR, RES_ERROR, "Worker table full");
        conn_mark_closing(c);
        return;
    }

    worker_t *w = &g_workers[g_nworkers++];
    memset(w, 0, sizeof(*w));
    w->id = g_next_worker_id++;
    w->conn = conn_index(c);
    w->state = WORKER_ALIVE;
    snprintf(w->addr, sizeof(w->addr), "%s", c->addr);
    snprintf(w->hostname, sizeof(w->hostname), "%s", r.hostname);
    w->total_cores = w->free_cores = r.cores;
    w->total_ram_mb = w->free_ram_mb = r.ram_mb;
    w->total_gpu = w->free_gpu = r.gpu;
    w->last_heartbeat = time(NULL);

    c->kind = CONN_WORKER;
    c->worker_id = w->id;

    p_register_ack_t ack = { w->id };
    conn_send(c, MSG_REGISTER_ACK, &ack, sizeof(ack));

    log_line("SCHEDULER", "Worker %d connected. Cores: %d, RAM: %dMB, GPU: %d",
             w->id, r.cores, r.ram_mb, r.gpu);
    sched_request();
}

void handle_drain(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    worker_t *w = worker_by_id(c->worker_id);
    if (!w || w->state == WORKER_DEAD)
        return;
    worker_set_state(w, WORKER_DRAINING, "drain requested by worker");
    /* No new jobs: sched_pass only matches ALIVE workers. */

    char msg[160];
    snprintf(msg, sizeof(msg),
             "[Event] WARNING: Worker %d DRAINING (finishing current jobs, accepting no new ones).",
             w->id);
    notify_worker_users(w, msg);
}

void workers_on_disconnect(conn_t *c)
{
    worker_t *w = worker_by_id(c->worker_id);
    if (!w)
        return;
    w->conn = -1;

    if (w->state == WORKER_DEAD)
        return;

    if (w->state == WORKER_DRAINING && w->nrunning == 0) {
        /* Graceful exit: its jobs already finished, nothing to rescue. */
        worker_set_state(w, WORKER_DEAD, "drained and disconnected");
        return;
    }

    /*
     * Unexpected drop (crash, kill -9, or a drain that died with jobs
     * still running). Treat it like missed heartbeats: SUSPECTED now,
     * and heartbeat_check() declares it DEAD ~6 s after its last
     * heartbeat, which rescues its jobs.
     */
    worker_mark_suspected(w, "connection lost");
}
