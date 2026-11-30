#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

void handle_nodes(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p;
    if (len != 0) {
        conn_send_result(c, MSG_REPLY, RES_BAD_ARGS, "Malformed nodes request\n");
        return;
    }
    if (g_nworkers == 0) {
        conn_send_result(c, MSG_REPLY, RES_OK, "No workers registered.\n");
        return;
    }

    char text[128 + MAX_WORKERS * 128];
    int header = snprintf(text, sizeof(text),
                          "ID    State       Cores free/total    RAM MB free/total    "
                          "GPU free/total    Jobs\n");
    size_t used = (size_t)header;
    for (int i = 0; i < g_nworkers; ++i) {
        const worker_t *w = &g_workers[i];
        int n = snprintf(text + used, sizeof(text) - used,
                         "%-5d %-11s %d/%d                 %d/%d                 %d/%d              %d\n",
                         w->id, worker_state_str(w->state), w->free_cores,
                         w->total_cores, w->free_ram_mb, w->total_ram_mb,
                         w->free_gpu, w->total_gpu, w->nrunning);
        if (n < 0 || (size_t)n >= sizeof(text) - used) {
            conn_send_result(c, MSG_REPLY, RES_ERROR, "Worker list too large\n");
            return;
        }
        used += (size_t)n;
    }
    p_result_t reply = { RES_OK };
    conn_send2(c, MSG_REPLY, &reply, sizeof(reply), text, (uint32_t)used);
}

static job_t *requested_job(conn_t *c, const uint8_t *p, uint32_t len)
{
    p_job_ref_t ref;
    if (len != sizeof(ref)) {
        conn_send_result(c, MSG_REPLY, RES_BAD_ARGS, "Malformed job request\n");
        return NULL;
    }
    memcpy(&ref, p, sizeof(ref));
    job_t *job = job_by_id(ref.job_id);
    if (!job)
        conn_send_result(c, MSG_REPLY, RES_NOT_FOUND, "Unknown job %d\n", ref.job_id);
    return job;
}

void handle_status(conn_t *c, const uint8_t *p, uint32_t len)
{
    const job_t *job = requested_job(c, p, len);
    if (!job)
        return;

    char worker[40] = "None";
    if (job->worker_id > 0)
        snprintf(worker, sizeof(worker), "Worker %d", job->worker_id);

    char details[512] = "";
    if (job->state == JOB_RUNNING) {
        snprintf(details, sizeof(details),
                 "Current RAM: %.2f MB / %d MB\nPage Faults: %" PRId64
                 "\nCPU Time: %.3f s\n",
                 job->telem.rss_kb / 1024.0, job->spec.ram_mb,
                 job->telem.page_faults, job->telem.cpu_time_ms / 1000.0);
    } else if (job_state_is_terminal(job->state)) {
        snprintf(details, sizeof(details), "Peak RAM: %.2f MB\n%s%s\n",
                 job->telem.peak_rss_kb / 1024.0,
                 job->diagnosis[0] ? "Diagnosis: " : "", job->diagnosis);
    }

    char checkpoint[128];
    job_checkpoint_summary(job, checkpoint, sizeof(checkpoint));
    conn_send_result(c, MSG_REPLY, RES_OK,
                     "[Job %d] Status: %s\nUser: %s\nAssigned to: %s\n"
                     "Attempt: %d\n%s%s\n",
                     job->id, job_state_str(job->state), job->user, worker,
                     job->attempt, details, checkpoint);
}

void handle_cancel(conn_t *c, const uint8_t *p, uint32_t len)
{
    job_t *job = requested_job(c, p, len);
    if (!job)
        return;

    if (job->state == JOB_RUNNING) {
        if (job_send_kill(job, KILL_CANCEL, c->user) < 0) {
            conn_send_result(c, MSG_REPLY, RES_BAD_STATE,
                             "Worker for job %d is unavailable\n", job->id);
            return;
        }
        conn_send_result(c, MSG_REPLY, RES_OK, "Cancellation requested for job %d\n",
                         job->id);
        return;
    }
    if (job->state != JOB_QUEUED && job->state != JOB_WAITING) {
        conn_send_result(c, MSG_REPLY, RES_BAD_STATE, "Job %d is %s\n",
                         job->id, job_state_str(job->state));
        return;
    }

    const char *previous = job_state_str(job->state);
    if (job->state == JOB_QUEUED)
        queue_remove(job);
    log_line("SCHEDULER", "Client '%s' cancelled Job %d", c->user, job->id);
    conn_send_result(c, MSG_REPLY, RES_OK, "Cancelled job %d\n", job->id);
    job_finish(job, JOB_CANCELLED, "[Event] Job %d %s -> CANCELLED (requested by %s).",
               job->id, previous, c->user);
}