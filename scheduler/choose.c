#include "sched.h"
#include "hooks.h"
#include "log.h"

worker_t *choose_worker(job_t *job, worker_t **candidates, int count)
{
    if (count <= 0)
        return NULL;

    worker_t *best = candidates[0];
    for (int i = 1; i < count; ++i) {
        worker_t *next = candidates[i];
        if (next->cpu_load_pct < best->cpu_load_pct ||
            (next->cpu_load_pct == best->cpu_load_pct && next->nrunning < best->nrunning))
            best = next;
    }
    for (int i = 0; i < count; ++i) {
        const worker_t *other = candidates[i];
        if (other == best)
            continue;
        if (best->cpu_load_pct != other->cpu_load_pct) {
            log_line("SCHEDULER", "Job %d -> Worker %d (chosen over %d: CPU %d%% vs %d%%)",
                     job->id, best->id, other->id, best->cpu_load_pct, other->cpu_load_pct);
        } else {
            log_line("SCHEDULER",
                     "Job %d -> Worker %d (chosen over %d: %d vs %d running jobs)",
                     job->id, best->id, other->id, best->nrunning, other->nrunning);
        }
    }
    return best;
}