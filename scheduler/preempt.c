/*
 * A priority 1 job that finds no worker may kill preemptible jobs to
 * make room:
 *   - pick a worker where killing preemptible jobs frees enough
 *     cores, RAM and GPUs
 *   - kill just enough of them, lowest priority first, newest first
 *     among equals
 *   - killed jobs go back to QUEUED without using an attempt, but are
 *     held until the priority 1 job has started
 *   - if the priority 1 job is cancelled or fails before starting,
 *     the hold is released
 *
 * Victims are marked by setting victim->preempt_hold_for to the id of
 * the priority 1 job. That one field is both the "kill already sent"
 * marker while the victim is still RUNNING, and the hold once it is
 * back in the queue.
 */
#include <stdlib.h>
#include <string.h>

#include "sched.h"
#include "log.h"

bool preempt_hold(job_t *j)
{
    if (j->preempt_hold_for == 0)
        return false;

    // Held only while the job we yielded to is still waiting to start
    job_t *winner = job_by_id(j->preempt_hold_for);
    if (winner && winner->state == JOB_QUEUED)
        return true;

    /*
     * The priority 1 job started, was cancelled, or failed:
     * release the hold so this job can be scheduled again.
     */
    log_line("SCHEDULER", "Job %d preemption hold released (Job %d is %s)",
             j->id, j->preempt_hold_for,
             winner ? job_state_str(winner->state) : "gone");
    j->preempt_hold_for = 0;
    return false;
}

// Victim order: lowest priority (highest number) first, then newest first
static int cmp_victims(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a;
    const job_t *y = *(job_t *const *)b;
    if (x->spec.prio != y->spec.prio)
        return y->spec.prio - x->spec.prio;
    return (y->submit_seq > x->submit_seq) - (y->submit_seq < x->submit_seq);
}

// Kills already sent on behalf of this job that haven't completed yet?
static bool kills_pending_for(const job_t *j)
{
    for (int id = 1; id <= g_last_job_id; id++) {
        job_t *v = g_jobs[id];
        if (v && v->state == JOB_RUNNING && v->preempt_hold_for == j->id)
            return true;
    }
    return false;
}

static bool fits_after(const worker_t *w, const job_t *j, int cores, int ram, int gpu)
{
    return w->free_cores + cores >= j->spec.cores &&
           w->free_ram_mb + ram  >= j->spec.ram_mb &&
           w->free_gpu + gpu     >= j->spec.gpu;
}

/*
 * For one worker: sort its preemptible jobs into victim order and
 * return how many must die for j to fit (0 if it can't be done).
 */
static int plan_for_worker(const worker_t *w, const job_t *j, job_t **victims)
{
    int n = 0;
    for (int i = 0; i < w->nrunning; i++) {
        job_t *v = job_by_id(w->running_jobs[i]);
        if (v && v->state == JOB_RUNNING && v->spec.preemptible &&
            v->preempt_hold_for == 0 &&      // not already being killed
            !v->migrating &&
            v->spec.prio > 1)                // never preempt another prio 1 job
            victims[n++] = v;
    }
    qsort(victims, (size_t)n, sizeof(victims[0]), cmp_victims);

    int cores = 0, ram = 0, gpu = 0;
    for (int k = 0; k < n; k++) {
        cores += victims[k]->spec.cores;
        ram   += victims[k]->spec.ram_mb;
        gpu   += victims[k]->spec.gpu;
        if (fits_after(w, j, cores, ram, gpu))
            return k + 1;                    // just enough, no more
    }
    return 0;
}

bool try_preempt(job_t *j)
{
    // Kills already on their way: wait for them, don't kill more
    if (kills_pending_for(j))
        return true;

    job_t *best_victims[MAX_JOBS_PER_WORKER];
    worker_t *best = NULL;
    int best_k = 0;

    // Choose the worker that needs the fewest kills
    for (int i = 0; i < g_nworkers; i++) {
        worker_t *w = &g_workers[i];
        if (w->state != WORKER_ALIVE || w->conn < 0)
            continue;
        if (w->total_cores < j->spec.cores || w->total_ram_mb < j->spec.ram_mb ||
            w->total_gpu < j->spec.gpu)
            continue;                        // could never fit here

        job_t *victims[MAX_JOBS_PER_WORKER];
        int k = plan_for_worker(w, j, victims);
        if (k > 0 && (best == NULL || k < best_k)) {
            best = w;
            best_k = k;
            memcpy(best_victims, victims, sizeof(victims[0]) * (size_t)k);
        }
    }
    if (!best)
        return false;

    for (int k = 0; k < best_k; k++) {
        job_t *v = best_victims[k];
        log_line("SCHEDULER", "Preempting Job %d (prio %d, user %s) on Worker %d for Job %d (prio 1, user %s)",
                 v->id, v->spec.prio, v->user, best->id, j->id, j->user);
        v->preempt_hold_for = j->id;
        job_send_kill(v, KILL_PREEMPT, NULL);
    }
    return true;
}