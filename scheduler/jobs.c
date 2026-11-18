/*
 * scheduler/jobs.c  -- job table, submit, job done  (Sec 3, 4A)
 */
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <string.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

job_t  *g_jobs[MAX_JOBS + 1];
int32_t g_last_job_id = 0;

static uint64_t g_submit_seq = 0;   //FIFO order: 1, 2, 3, ... 


static void submit_reply(conn_t *c, result_t res, int32_t job_id, job_state_t st, const char *msg){
    p_submit_resp_t r;
    memset(&r, 0, sizeof(r));
    r.result = res;
    r.job_id = job_id;
    r.initial_state = st;
    conn_send2(c, MSG_SUBMIT_RESP, &r, sizeof(r), msg, (uint32_t)strlen(msg));
}

static const char *validate_spec(const job_spec_t *s){
    if (s->binary[0] == '\0')          return "Missing binary";
    if (s->cores <= 0)                 return "-cores must be > 0";
    if (s->ram_mb <= 0)                return "-ram must be > 0";
    if (s->time_sec <= 0)              return "-time must be > 0";
    if (s->prio < 1 || s->prio > 3)    return "-prio must be 1, 2 or 3";
    if (s->gpu < 0)                    return "-gpu must be >= 0";
    if (s->group < 0)                  return "-group must be a positive integer";
    if (s->every_sec < 0)              return "-every must be > 0";
    if (s->every_sec > 0 && s->depends_on[0] != '\0')
        return "-every cannot be combined with -depends-on";
    return NULL;   //NULL means valid 
}

void handle_submit(conn_t *c, const uint8_t *p, uint32_t len){
    // 1. Unpack 
    if (len < sizeof(p_submit_t)) {
        submit_reply(c, RES_BAD_ARGS, 0, JOB_QUEUED, "Malformed submit");
        return;
    }
    p_submit_t req;
    memcpy(&req, p, sizeof(req));
    job_spec_t *spec = &req.spec;
    spec->binary[MAX_PATH_LEN - 1] = '\0';        //force strings to end 
    spec->depends_on[MAX_DEPS_STR - 1] = '\0';

    //2. Validate 
    const char *err = validate_spec(spec);
    if (err) {
        submit_reply(c, RES_BAD_ARGS, 0, JOB_QUEUED, err);
        return;
    }

    //3. Cron templates are not jobs 
    if (spec->every_sec > 0) {
        cron_on_submit(c, spec);
        return;
    }

    //4. Capacity: reject BEFORE creating anything 
    if (queue_count() >= QUEUE_CAPACITY) {
        submit_reply(c, RES_QUEUE_FULL, 0, JOB_QUEUED, "Queue is full");
        log_line("SCHEDULER", "Submit from %s rejected: QUEUE_FULL", c->user);
        return;
    }
    if (g_last_job_id >= MAX_JOBS) {
        submit_reply(c, RES_ERROR, 0, JOB_QUEUED, "Job table full");
        return;
    }

    //5. Create the job 
    job_t *j = calloc(1, sizeof(*j));      /* calloc = all fields start at 0 */
    if (!j) {
        submit_reply(c, RES_ERROR, 0, JOB_QUEUED, "Out of memory");
        return;
    }
    time_t now = time(NULL);
    j->id           = g_last_job_id + 1;
    snprintf(j->user, sizeof(j->user), "%s", c->user);
    j->owner_conn   = conn_index(c);
    j->spec         = *spec;
    j->state        = JOB_QUEUED;
    j->submit_seq   = ++g_submit_seq;
    j->submit_time  = now;
    j->queued_since = now;                 /* aging starts here */
    j->eff_prio     = spec->prio;
    j->worker_id    = -1;                  /* not placed yet */
    j->attempt      = 1;

    /* 6. Executable caching prep (Sec 13, worker teammate's hook) */
    cache_prepare_job(j);

    /* 7. Dependencies (Sec 8, Ananya's hook): may set state to WAITING */
    char dep_err[256] = "";
    if (deps_on_submit(j, dep_err, sizeof(dep_err)) < 0) {
        submit_reply(c, RES_BAD_DEP, 0, JOB_QUEUED,
                     dep_err[0] ? dep_err : "Invalid dependency");
        free(j);
        return;
    }

    /* 8. Store it in the table, then the queue */
    g_jobs[j->id] = j;
    g_last_job_id = j->id;
    if (j->state == JOB_QUEUED)
        queue_push(j, false);              /* can't fail: checked in step 4 */

    /* 9. Reply, log, schedule */
    submit_reply(c, RES_OK, j->id, j->state, "");
    log_line("SCHEDULER", "Job %d SUBMITTED by %s (%s, %d cores, %dMB, prio %d)%s",
             j->id, j->user, spec->binary, spec->cores, spec->ram_mb, spec->prio,
             j->state == JOB_WAITING ? " -> WAITING" : "");
    sched_request();
}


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


void handle_job_done(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
    /* TODO (next step): free worker resources, decide final state from
     * kill_reason / exit status, event to owner, logstore_job_finished,
     * on_job_terminal, sched_request. */
}
