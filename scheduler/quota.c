#include <string.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

static int32_t logged_against[MAX_JOBS + 1];
static bool skipped_last_pass[MAX_JOBS + 1];

void quota_pass_begin(void)
{
    for (int32_t id = 1; id <= g_last_job_id; ++id) {
        if (!skipped_last_pass[id])
            logged_against[id] = 0;
        skipped_last_pass[id] = false;
    }
}

static int64_t running_cores(const char *user)
{
    int64_t cores = 0;
    for (int i = 0; i < g_nworkers; ++i) {
        const worker_t *worker = &g_workers[i];
        for (int k = 0; k < worker->nrunning; ++k) {
            const job_t *job = job_by_id(worker->running_jobs[k]);
            if (job && job->state == JOB_RUNNING && strcmp(job->user, user) == 0)
                cores += job->spec.cores;
        }
    }
    return cores;
}

bool quota_should_skip(job_t *job)
{
    int64_t cluster_cores = 0;
    for (int i = 0; i < g_nworkers; ++i)
        if (g_workers[i].state != WORKER_DEAD)
            cluster_cores += g_workers[i].total_cores;

    int64_t quota_scaled = cluster_cores * QUOTA_PERCENT;
    if (cluster_cores == 0 || 100 * running_cores(job->user) <= quota_scaled)
        return false;

    for (int32_t id = 1; id <= g_last_job_id; ++id) {
        const job_t *other = g_jobs[id];
        if (!other || other->state != JOB_QUEUED || strcmp(other->user, job->user) == 0 ||
            100 * running_cores(other->user) > quota_scaled)
            continue;

        skipped_last_pass[job->id] = true;
        if (logged_against[job->id] != other->id) {
            log_line("SCHEDULER",
                     "Skipping Job %d (user %s, quota exceeded) in favor of Job %d (user %s)",
                     job->id, job->user, other->id, other->user);
            logged_against[job->id] = other->id;
        }
        return true;
    }
    return false;
}