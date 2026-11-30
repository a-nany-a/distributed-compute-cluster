/*
 * scheduler/jobs.c  -- job table, submit, job done  (Sec 3, 4A)
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

job_t  *g_jobs[MAX_JOBS + 1];
int32_t g_last_job_id = 0;
static uint64_t g_submit_seq = 0;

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

static void submit_reply(conn_t *c, result_t res, int32_t job_id,
                         job_state_t st, const char *msg)
{
    p_submit_resp_t r;
    memset(&r, 0, sizeof(r));
    r.result = res;
    r.job_id = job_id;
    r.initial_state = st;
    conn_send2(c, MSG_SUBMIT_RESP, &r, sizeof(r), msg, (uint32_t)strlen(msg));
}

static const char *validate_spec(const job_spec_t *s)
{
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
    return NULL;
}

void handle_submit(conn_t *c, const uint8_t *p, uint32_t len)
{
    // 1. Unpack
    if (len < sizeof(p_submit_t)) {
        submit_reply(c, RES_BAD_ARGS, 0, JOB_QUEUED, "Malformed submit");
        return;
    }
    p_submit_t req;
    memcpy(&req, p, sizeof(req));
    job_spec_t *spec = &req.spec;
    spec->binary[MAX_PATH_LEN - 1] = '\0';
    spec->depends_on[MAX_DEPS_STR - 1] = '\0';

    // 2. Validate
    const char *err = validate_spec(spec);
    if (err) {
        submit_reply(c, RES_BAD_ARGS, 0, JOB_QUEUED, err);
        return;
    }

    // 3. Cron templates are not jobs (Sec 12)
    if (spec->every_sec > 0) {
        cron_on_submit(c, spec);
        return;
    }

    job_t *job = NULL;
    char reason[256] = "";
    result_t result = job_enqueue_new(spec, c->user, conn_index(c), 0, 0,
                                      &job, reason, sizeof(reason));
    if (result != RES_OK) {
        submit_reply(c, result, 0, JOB_QUEUED, reason);
        if (result == RES_QUEUE_FULL)
            log_line("SCHEDULER", "Submit from %s rejected: QUEUE_FULL", c->user);
        return;
    }
    submit_reply(c, RES_OK, job->id, job->state, "");
    deps_check_waiting(job);
}

/* Admit an ordinary submit or a cron run using the same queue and sequence. */
result_t job_enqueue_new(const job_spec_t *spec, const char *user, int owner_conn,
                         int32_t cron_id, int32_t cron_run, job_t **out,
                         char *reason, size_t reason_size)
{
    if (queue_count() >= QUEUE_CAPACITY) {
        snprintf(reason, reason_size, "Queue is full");
        return RES_QUEUE_FULL;
    }
    if (g_last_job_id >= MAX_JOBS) {
        snprintf(reason, reason_size, "Job table full");
        return RES_ERROR;
    }

    job_t *j = calloc(1, sizeof(*j));
    if (!j) {
        snprintf(reason, reason_size, "Out of memory");
        return RES_ERROR;
    }
    time_t now = time(NULL);
    j->id           = g_last_job_id + 1;
    snprintf(j->user, sizeof(j->user), "%s", user);
    j->owner_conn   = owner_conn;
    j->spec         = *spec;
    j->state        = JOB_QUEUED;
    j->submit_time  = now;
    j->queued_since = now;
    j->eff_prio     = spec->prio;
    j->worker_id    = -1;
    j->attempt      = 1;
    j->cron_id      = cron_id;
    j->cron_run     = cron_run;

    if (deps_on_submit(j, reason, reason_size) < 0) {
        free(j);
        return RES_BAD_DEP;
    }
    cache_prepare_job(j);
    if (j->state == JOB_QUEUED && queue_push(j, false) < 0) {
        snprintf(reason, reason_size, "Could not add job to the queue");
        free(j);
        return RES_ERROR;
    }

    j->submit_seq = ++g_submit_seq;
    g_jobs[j->id] = j;
    g_last_job_id = j->id;
    *out = j;
    log_line("SCHEDULER", "Job %d SUBMITTED by %s (%s, %d cores, %dMB, prio %d)%s",
             j->id, j->user, spec->binary, spec->cores, spec->ram_mb, spec->prio,
             j->state == JOB_WAITING ? " -> WAITING" : "");
    sched_request();
    return RES_OK;
}

// ------------------------------------------------------------------
// Lifecycle helpers, shared with heartbeat.c, preempt.c, migrate.c
// and Ananya's cancel handler.
// ------------------------------------------------------------------

// Who asked for each cancel, so the final event can name them (Sec 5C)
static char g_cancel_by[MAX_JOBS + 1][MAX_USERNAME];

/*
 * Give the job's resources back to its worker and drop it from the
 * worker's running list. Returns false if the job was not on that
 * worker's list, which makes calling it twice harmless.
 */
bool job_release_from_worker(job_t *j)
{
    worker_t *w = worker_by_id(j->worker_id);
    if (!w)
        return false;
    for (int i = 0; i < w->nrunning; i++) {
        if (w->running_jobs[i] == j->id) {
            w->running_jobs[i] = w->running_jobs[--w->nrunning];
            w->free_cores  += j->spec.cores;
            w->free_ram_mb += j->spec.ram_mb;
            w->free_gpu    += j->spec.gpu;
            return true;
        }
    }
    return false;
}

/*
 * Put a job back in the queue (rescue, preemption, migration).
 * Forced push: the scheduler never drops a job it requeues itself.
 */
void job_requeue(job_t *j)
{
    if (j->state == JOB_LOST)
        j->state = JOB_QUEUED;          // already logged as "RUNNING -> LOST -> QUEUED"
    else
        job_set_state(j, JOB_QUEUED);
    j->worker_id    = -1;
    j->migrating    = false;
    j->queued_since = time(NULL);       // aging restarts from now
    queue_push(j, true);
    sched_request();
}

/*
 * Move a job to a terminal state, tell its owner, and run the hooks
 * that react to finished jobs (log followers, dependencies).
 */
void job_finish(job_t *j, job_state_t final_state, const char *event_fmt, ...)
{
    if (j->state == JOB_LOST) {
        j->state = final_state;         // already logged by heartbeat.c
    } else if (final_state == JOB_CANCELLED && j->kill_reason == KILL_CANCEL) {
        // "RUNNING -> CANCELLED (kill sent ...)" was logged by job_send_kill
        log_line("SCHEDULER", "Job %d kill confirmed by Worker %d, resources freed",
                 j->id, j->worker_id);
        j->state = final_state;
    } else {
        job_set_state(j, final_state);
    }
    j->end_time = time(NULL);
    j->worker_id = -1;
    j->migrating = false;

    char msg[512];
    va_list ap;
    va_start(ap, event_fmt);
    vsnprintf(msg, sizeof(msg), event_fmt, ap);
    va_end(ap);
    notify_user(j->user, "%s", msg);

    logstore_job_finished(j);
    on_job_terminal(j);
    sched_request();
}

/*
 * Ask the job's worker to SIGKILL it (cancel or preemption).
 * The job stays RUNNING until the worker confirms with JOB_DONE,
 * because only then are its resources really free.
 */
int job_send_kill(job_t *j, kill_reason_t why, const char *requested_by)
{
    worker_t *w = worker_by_id(j->worker_id);
    if (j->state != JOB_RUNNING || !w || w->conn < 0)
        return -1;

    if (why == KILL_CANCEL && requested_by)
        snprintf(g_cancel_by[j->id], MAX_USERNAME, "%s", requested_by);

    p_kill_job_t k = { j->id, why };
    conn_send(&g_conns[w->conn], MSG_KILL_JOB, &k, sizeof(k));

    if (why == KILL_CANCEL)
        log_line("SCHEDULER", "Job %d RUNNING -> CANCELLED (kill sent, requested by %s)",
                 j->id, requested_by ? requested_by : "?");
    else
        log_line("SCHEDULER", "Job %d kill sent to Worker %d (preemption)", j->id, w->id);
    return 0;
}

// ------------------------------------------------------------------
// JOB_DONE from a worker
// ------------------------------------------------------------------
void handle_job_done(conn_t *c, const uint8_t *p, uint32_t len)
{
    if (len < sizeof(p_job_done_t))
        return;
    p_job_done_t d;
    memcpy(&d, p, sizeof(d));
    d.diagnosis[MAX_DIAG_LEN - 1] = '\0';

    job_t *j = job_by_id(d.job_id);

    /*
     * Stale-message guard: ignore reports about jobs that are no longer
     * RUNNING on this worker (e.g. the worker was declared DEAD and the
     * job was already rescued elsewhere).
     */
    if (!j || j->state != JOB_RUNNING || j->worker_id != c->worker_id) {
        log_line("SCHEDULER", "Ignoring stale JOB_DONE for Job %d from Worker %d",
                 d.job_id, c->worker_id);
        return;
    }

    int32_t from_worker = j->worker_id;
    job_release_from_worker(j);

    // Record the result for status (Sec 5D/5E)
    j->exit_code         = d.exit_code;
    j->term_signal       = d.term_signal;
    j->kill_reason       = (kill_reason_t)d.kill_reason;
    j->telem.peak_rss_kb = d.peak_rss_kb;
    j->telem.cpu_time_ms = d.cpu_time_ms;
    snprintf(j->diagnosis, sizeof(j->diagnosis), "%s", d.diagnosis);

    switch (j->kill_reason) {
    case KILL_PREEMPT:
        // Not a fault: no attempt used (Sec 10)
        notify_user(j->user, "[Event] Job %d preempted on Worker %d, moved back to QUEUED.",
                    j->id, from_worker);
        job_requeue(j);
        break;

    case KILL_MIGRATE:
        // Not a fault: no attempt used; avoid the worker it left (Sec 14)
        j->migrated_from = from_worker;
        if (j->ckpt_data)
            notify_user(j->user, "[Event] Job %d stopped on Worker %d and moved back to QUEUED; "
                        "it resumes from checkpoint #%u.", j->id, from_worker, j->ckpt_seq);
        else
            notify_user(j->user, "[Event] Job %d stopped on Worker %d and moved back to QUEUED; "
                        "no checkpoint, it restarts from the beginning.", j->id, from_worker);
        job_requeue(j);
        break;

    case KILL_CANCEL:
        job_finish(j, JOB_CANCELLED, "[Event] Job %d RUNNING -> CANCELLED (requested by %s).",
                   j->id, g_cancel_by[j->id][0] ? g_cancel_by[j->id] : j->user);
        break;

    default:
        if (d.exited_normally && d.exit_code == 0) {
            job_finish(j, JOB_COMPLETED, "[Event] Job %d COMPLETED successfully.", j->id);
        } else {
            const char *why = j->diagnosis[0] ? j->diagnosis : "Unknown failure";
            log_line("SCHEDULER", "[ERROR] Job %d Failed. Diagnosis: %s", j->id, why);
            job_finish(j, JOB_FAILED, "[Event] Job %d FAILED. Reason: %s", j->id, why);
        }
        break;
    }
}