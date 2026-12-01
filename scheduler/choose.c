#include "sched.h"
#include "hooks.h"
#include "log.h"
#include <string.h>

static bool has_cached_binary(
    const worker_t *w,
    const job_t *job
)
{
    if (!job->binary_is_file)
        return false;

    for (int i = 0; i < w->ncached; i++) {
        if (strcmp(w->cached[i], job->binary_hash) == 0) {
            return true;
        }
    }

    return false;
}

static bool better_worker(
    const worker_t *next,
    const worker_t *best,
    const job_t *job
)
{
    bool next_idle = next->nrunning == 0;
    bool best_idle = best->nrunning == 0;

    if (next_idle != best_idle)
        return next_idle;

    bool next_cached = has_cached_binary(next, job);
    bool best_cached = has_cached_binary(best, job);

    if (next_cached != best_cached)
        return next_cached;

    if (next->cpu_load_pct != best->cpu_load_pct)
        return next->cpu_load_pct < best->cpu_load_pct;

    return next->nrunning < best->nrunning;
}

worker_t *choose_worker(job_t *job, worker_t **candidates, int count)
{
    if (count <= 0)
        return NULL;

    worker_t *best = candidates[0];
    for (int i = 1; i < count; ++i) {
        worker_t *next = candidates[i];
        if (better_worker(next, best, job))
            best = next;
    }
    for (int i = 0; i < count; ++i) {
        const worker_t *other = candidates[i];
        if (other == best)
            continue;
        if ((best->nrunning == 0) != (other->nrunning == 0)) {
            log_line("SCHEDULER", "Job %d -> Worker %d (chosen over %d: idle vs busy)",
                     job->id, best->id, other->id);
        } else if (has_cached_binary(best, job) != has_cached_binary(other, job)) {
            log_line("SCHEDULER",
                     "Job %d -> Worker %d (chosen over %d: binary cached vs not cached, both %s)",
                     job->id, best->id, other->id, best->nrunning == 0 ? "idle" : "busy");
        } else if (best->cpu_load_pct != other->cpu_load_pct) {
            log_line("SCHEDULER", "Job %d -> Worker %d (chosen over %d: CPU %d%% vs %d%%)",
                     job->id, best->id, other->id, best->cpu_load_pct, other->cpu_load_pct);
        } else if (best->nrunning != other->nrunning) {
            log_line("SCHEDULER",
                     "Job %d -> Worker %d (chosen over %d: %d vs %d running jobs)",
                     job->id, best->id, other->id, best->nrunning, other->nrunning);
        } else {
            log_line("SCHEDULER", "Job %d -> Worker %d (tied with Worker %d)",
                     job->id, best->id, other->id);
        }
    }
    return best;
}