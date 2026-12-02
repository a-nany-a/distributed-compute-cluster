/*
scheduler/sched_pass.c

One scheduling pass (Sec 4B, "Order of Scheduling Decisions"):
1. Order the QUEUED jobs (FIFO: submission order;
    PRIORITY: effective priority with aging, then older first)
2. For each job: hold check -> quota check -> match workers
3. If workers match: choose one and start the job there
4. If none match: (prio 1 tries preemption) FIFO stops, PRIORITY moves on
 */

#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

//Effective priority after aging: improves by 1 every AGING_INTERVAL_S, min 1
static int effective_prio(const job_t *j, time_t now){
    if (g_cfg.algo != ALGO_PRIORITY)
        return j->spec.prio;
    int waited = (int)(now - j->queued_since);
    int p = j->spec.prio - waited / AGING_INTERVAL_S;
    return p < 1 ? 1 : p;
}

static int cmp_fifo(const void *a, const void *b){
    const job_t *x = *(job_t *const *)a;
    const job_t *y = *(job_t *const *)b;
    return (x->submit_seq > y->submit_seq) - (x->submit_seq < y->submit_seq);
}

static int cmp_priority(const void *a, const void *b){
    const job_t *x = *(job_t *const *)a;
    const job_t *y = *(job_t *const *)b;
    if (x->eff_prio != y->eff_prio)
        return x->eff_prio - y->eff_prio;    // lower number = higher priority
    return cmp_fifo(a, b);                   // same priority: older first
}

//Step 2 check: can this worker take this job right now?
static bool worker_fits(const worker_t *w, const job_t *j){
    return w->state == WORKER_ALIVE &&          // not SUSPECTED, DEAD or DRAINING
           w->conn >= 0 &&
           w->nrunning < MAX_JOBS_PER_WORKER &&
           w->free_cores  >= j->spec.cores &&
           w->free_ram_mb >= j->spec.ram_mb &&
           w->free_gpu    >= j->spec.gpu;
}

//Fill cands with every worker that qualifies; returns how many
static int match_workers(const job_t *j, worker_t **cands){
    int n = 0;
    for (int i = 0; i < g_nworkers; i++)
        if (worker_fits(&g_workers[i], j))
            cands[n++] = &g_workers[i];

    //Sec 14: a migrated job avoids the worker it left, but only if some other worker qualifies.
    
    if (j->migrated_from > 0 && n > 1) {
        int k = 0;
        for (int i = 0; i < n; i++)
            if (cands[i]->id != j->migrated_from)
                cands[k++] = cands[i];
        n = k;
    }
    return n;
}

// Reserve resources on w, mark the job RUNNING, and send it to the worker
static void start_job(job_t *j, worker_t *w){
    conn_t *wc = &g_conns[w->conn];

    //Bookkeeping first, so the state is consistent even if a send fails
    w->free_cores  -= j->spec.cores;
    w->free_ram_mb -= j->spec.ram_mb;
    w->free_gpu    -= j->spec.gpu;
    w->running_jobs[w->nrunning++] = j->id;

    queue_remove(j);
    j->worker_id     = w->id;
    j->start_time    = time(NULL);
    j->migrated_from = 0;
    job_set_state(j, JOB_RUNNING);

    //1. The assignment itself
    p_job_assign_t a;
    memset(&a, 0, sizeof(a));
    a.job_id         = j->id;
    a.attempt        = j->attempt;
    a.spec           = j->spec;
    memcpy(a.hash, j->binary_hash, sizeof(a.hash));
    a.binary_mode    = j->binary_is_file ? BIN_FOLLOWS : BIN_BY_NAME;
    a.has_checkpoint = j->ckpt_data != NULL;
    conn_send(wc, MSG_JOB_ASSIGN, &a, sizeof(a));

    //2. Saved checkpoint, if any (Sec 14)
    if (j->ckpt_data) {
        p_checkpoint_t cp = { j->id, j->ckpt_seq, j->ckpt_len };
        conn_send2(wc, MSG_CHECKPOINT_DATA, &cp, sizeof(cp), j->ckpt_data, j->ckpt_len);
    }

    //3. Binary or "already cached" (Sec 13, worker teammate's hook)
    if (j->binary_is_file)
        send_binary_or_cached(j, w);

    log_line("SCHEDULER", "Job %d assigned to Worker %d (attempt %d)",
             j->id, w->id, j->attempt);
    if (j->attempt > 1)
        notify_user(j->user, "[Event] Job %d (attempt %d) RUNNING on Worker %d.",
                    j->id, j->attempt, w->id);
    else
        notify_user(j->user, "[Event] Job %d RUNNING on Worker %d.", j->id, w->id);
}

void sched_pass(void){
    static job_t *jobs[QUEUE_CAPACITY * 4];
    worker_t *cands[MAX_WORKERS];

    int n = queue_snapshot(jobs, (int)(sizeof(jobs) / sizeof(jobs[0])));
    if (n == 0)
        return;

    quota_pass_begin();

    //Step 1: order
    time_t now = time(NULL);
    for (int i = 0; i < n; i++) {
        int np = effective_prio(jobs[i], now);
        //Sec 4B: log each aging step, e.g. "Job 2 aged: priority 3 -> 2 (waited 10s)"
        if (g_cfg.algo == ALGO_PRIORITY && np < jobs[i]->eff_prio)
            log_line("SCHEDULER", "Job %d aged: priority %d -> %d (waited %lds)",
                     jobs[i]->id, jobs[i]->eff_prio, np,
                     (long)(now - jobs[i]->queued_since));
        jobs[i]->eff_prio = np;
    }
    qsort(jobs, (size_t)n, sizeof(jobs[0]),
          g_cfg.algo == ALGO_FIFO ? cmp_fifo : cmp_priority);

    for (int i = 0; i < n; i++) {
        job_t *j = jobs[i];
        if (j->state != JOB_QUEUED)
            continue;

        //Sec 10: a preempted job waits until the prio-1 job that took its place starts
        if (preempt_hold(j))
            continue;

        //Sec 11: user over quota and someone else is waiting
        if (quota_should_skip(j))
            continue;

        //Steps 2 and 3: match, then choose
        int nc = match_workers(j, cands);
        if (nc > 0) {
            worker_t *w = choose_worker(j, cands, nc);
            if (!w)
                w = cands[0];
            start_job(j, w);
            continue;
        }

        //Step 4: no worker qualifies; a priority 1 job tries preemption (Sec 10)
        if (j->spec.prio == 1)
            try_preempt(j);
        if (g_cfg.algo == ALGO_FIFO)
            break;                  // oldest job blocks everything behind it
    }
}