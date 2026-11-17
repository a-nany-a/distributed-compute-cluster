/*
 * scheduler/jobs.c  -- job table, submit, job done  (Sec 3, 4A)
 */
#include <stdlib.h>
#include <string.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

job_t  *g_jobs[MAX_JOBS + 1];
int32_t g_last_job_id = 0;

job_t *job_by_id(int32_t id)
{
    if (id < 1 || id > g_last_job_id)
        return NULL;
    return g_jobs[id];
}

void job_set_state(job_t *j, job_state_t s)
{
    log_line("SCHEDULER", "Job %d %s -> %s", j->id,
             job_state_str(j->state), job_state_str(s));
    j->state = s;
}

void handle_submit(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    /* TODO (next step): validate spec, cron_on_submit if every_sec > 0,
     * allocate job_t, cache_prepare_job, deps_on_submit, queue_push,
     * reply MSG_SUBMIT_RESP, log "Job N SUBMITTED by user", sched_request. */
    p_submit_resp_t r = { RES_ERROR, 0, 0, 0 };
    conn_send2(c, MSG_SUBMIT_RESP, &r, sizeof(r), "submit not implemented yet", 26);
}

void handle_job_done(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
    /* TODO (next step): free worker resources, decide final state from
     * kill_reason / exit status, event to owner, logstore_job_finished,
     * on_job_terminal, sched_request. */
}
