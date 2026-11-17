/*
 * scheduler/heartbeat.c  (Sec 4C)  -- M2
 */
#include <string.h>
#include <time.h>

#include "sched.h"
#include "log.h"

void handle_heartbeat(conn_t *c, const uint8_t *p, uint32_t len)
{
    worker_t *w = worker_by_id(c->worker_id);
    if (!w || len < sizeof(p_heartbeat_t))
        return;
    p_heartbeat_t hb;
    memcpy(&hb, p, sizeof(hb));

    w->last_heartbeat = time(NULL);
    w->missed_heartbeats = 0;
    w->cpu_load_pct = hb.cpu_load_pct;
    if (w->state == WORKER_SUSPECTED)
        worker_set_state(w, WORKER_ALIVE, "heartbeat received");

    /* TODO (M2): copy the njobs job_telemetry_t entries into each job_t. */
    sched_request();
}

void heartbeat_check(void)
{
    /* TODO (M2): for each non-DEAD worker, missed = (now - last_heartbeat)
     * / HEARTBEAT_INTERVAL_S; SUSPECTED at 1, worker_declare_dead at 3,
     * notify owners of affected jobs. */
}

void worker_declare_dead(worker_t *w, const char *why)
{
    worker_set_state(w, WORKER_DEAD, why);
    /* TODO (M2): RUNNING jobs on w -> LOST -> QUEUED (attempt+1, force push)
     * or FAILED_PERMANENT after MAX_ATTEMPTS; events to owners. */
}
