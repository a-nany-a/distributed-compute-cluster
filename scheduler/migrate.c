/*
 * scheduler/migrate.c  (Sec 14)
 *
 * Checkpoints and live migration, scheduler side:
 *   - keep the latest checkpoint per job (sent by the worker when the
 *     job rewrites $OSN_CHECKPOINT_DIR/state)
 *   - `migrate <job_id>`: tell the job's worker to SIGTERM it, then
 *     SIGKILL 2 s later; the job goes back to QUEUED without using an
 *     attempt and avoids the worker it left (handle_job_done, sched_pass)
 *   - whenever the job starts again, sched_pass sends the saved
 *     checkpoint right after JOB_ASSIGN
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sched.h"
#include "log.h"

void handle_checkpoint(conn_t *c, const uint8_t *p, uint32_t len)
{
    if (len < sizeof(p_checkpoint_t))
        return;
    p_checkpoint_t cp;
    memcpy(&cp, p, sizeof(cp));

    job_t *j = job_by_id(cp.job_id);
    if (!j || j->state != JOB_RUNNING || j->worker_id != c->worker_id)
        return;                              // stale: job moved on
    if (cp.size > CHECKPOINT_MAX || len < sizeof(cp) + cp.size) {
        log_line("SCHEDULER", "Job %d: ignoring bad checkpoint (%u bytes)", j->id, cp.size);
        return;
    }

    uint8_t *data = malloc(cp.size ? cp.size : 1);
    if (!data)
        return;
    memcpy(data, p + sizeof(cp), cp.size);

    free(j->ckpt_data);
    j->ckpt_data = data;
    j->ckpt_len  = cp.size;
    j->ckpt_seq++;                           // our own numbering: #1, #2, ...
    j->ckpt_time = time(NULL);

    log_line("SCHEDULER", "Job %d checkpoint #%u saved (%u bytes) from Worker %d",
             j->id, j->ckpt_seq, j->ckpt_len, c->worker_id);
}

void handle_migrate(conn_t *c, const uint8_t *p, uint32_t len)
{
    if (len < sizeof(p_job_ref_t)) {
        conn_send_result(c, MSG_REPLY, RES_BAD_ARGS, "Usage: migrate <job_id>");
        return;
    }
    p_job_ref_t ref;
    memcpy(&ref, p, sizeof(ref));

    job_t *j = job_by_id(ref.job_id);
    if (!j) {
        conn_send_result(c, MSG_REPLY, RES_NOT_FOUND,
                         "Error: Job %d does not exist.", ref.job_id);
        return;
    }
    if (j->state != JOB_RUNNING) {
        conn_send_result(c, MSG_REPLY, RES_BAD_STATE,
                         "Error: Job %d is not RUNNING (state: %s).",
                         j->id, job_state_str(j->state));
        return;
    }
    if (j->migrating) {
        conn_send_result(c, MSG_REPLY, RES_BAD_STATE,
                         "Error: Job %d is already being migrated.", j->id);
        return;
    }
    worker_t *w = worker_by_id(j->worker_id);
    if (!w || w->conn < 0) {
        conn_send_result(c, MSG_REPLY, RES_ERROR,
                         "Error: Job %d's worker is unreachable.", j->id);
        return;
    }

    p_job_ref_t m = { j->id };
    conn_send(&g_conns[w->conn], MSG_MIGRATE_JOB, &m, sizeof(m));
    j->migrating = true;

    log_line("SCHEDULER", "Job %d migration off Worker %d requested by %s (SIGTERM, SIGKILL after %ds)",
             j->id, w->id, c->user, MIGRATE_GRACE_S);

    if (j->ckpt_data)
        conn_send_result(c, MSG_REPLY, RES_OK,
                         "[Client] Migrating Job %d off Worker %d. It will resume from checkpoint #%u.",
                         j->id, w->id, j->ckpt_seq);
    else
        conn_send_result(c, MSG_REPLY, RES_OK,
                         "[Client] Migrating Job %d off Worker %d. No checkpoint yet; it will restart from the beginning.",
                         j->id, w->id);
}

// One line for `status`, e.g. "Checkpoint: #5, 312 bytes, 4s ago"
void job_checkpoint_summary(const job_t *j, char *buf, size_t n)
{
    if (!j->ckpt_data) {
        snprintf(buf, n, "Checkpoint: none");
        return;
    }
    long age = (long)(time(NULL) - j->ckpt_time);
    snprintf(buf, n, "Checkpoint: #%u, %u bytes, %lds ago", j->ckpt_seq, j->ckpt_len, age);
}