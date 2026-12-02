/*Failure detection and job rescue.
- Workers send a heartbeat every HEARTBEAT_INTERVAL_S (2 s).
- 1 missed  -> SUSPECTED (no new jobs, users warned)
- 3 missed  -> DEAD: RUNNING jobs go RUNNING -> LOST -> QUEUED, or FAILED_PERMANENT once MAX_ATTEMPTS is used 
- A heartbeat while SUSPECTED -> back to ALIVE.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

/*Heartbeat arrival times in milliseconds, indexed like g_workers.
time() only counts whole seconds, which is too coarse: an on-time
heartbeat can look 2s old and make a healthy worker flap to SUSPECTED.
 */
static int64_t g_last_hb_ms[MAX_WORKERS];

//An interval of slack so a slightly late heartbeat is not "missed"
#define HEARTBEAT_GRACE_MS 1000

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
Send the same event once to every distinct user with a job
running on this worker.
 */
void notify_worker_users(const worker_t *w, const char *msg)
{
    char sent[MAX_JOBS_PER_WORKER][MAX_USERNAME];
    int nsent = 0;

    for (int i = 0; i < w->nrunning; i++) {
        job_t *j = job_by_id(w->running_jobs[i]);
        if (!j)
            continue;
        bool dup = false;
        for (int k = 0; k < nsent; k++)
            if (strcmp(sent[k], j->user) == 0)
                dup = true;
        if (dup)
            continue;
        notify_user(j->user, "%s", msg);
        strcpy(sent[nsent++], j->user);
    }
}

void worker_mark_suspected(worker_t *w, const char *why)
{
    if (w->state == WORKER_SUSPECTED || w->state == WORKER_DEAD)
        return;
    worker_set_state(w, WORKER_SUSPECTED, why);
    char msg[128];
    snprintf(msg, sizeof(msg),
             "[Event] WARNING: Worker %d SUSPECTED (%s).", w->id, why);
    notify_worker_users(w, msg);
}

void handle_heartbeat(conn_t *c, const uint8_t *p, uint32_t len)
{
    worker_t *w = worker_by_id(c->worker_id);
    if (!w || w->state == WORKER_DEAD || len < sizeof(p_heartbeat_t))
        return;

    p_heartbeat_t hb;
    memcpy(&hb, p, sizeof(hb));

    w->last_heartbeat    = time(NULL);
    g_last_hb_ms[w - g_workers] = now_ms();
    w->missed_heartbeats = 0;
    w->cpu_load_pct      = hb.cpu_load_pct;
    if (w->state == WORKER_SUSPECTED)
        worker_set_state(w, WORKER_ALIVE, "heartbeat received");

    // Per-job telemetry follows the fixed header (Sec 5D)
    uint32_t room = (len - sizeof(hb)) / sizeof(job_telemetry_t);
    uint32_t n = hb.njobs < 0 ? 0 : (uint32_t)hb.njobs;
    if (n > room)
        n = room;
    for (uint32_t i = 0; i < n; i++) {
        job_telemetry_t t;
        memcpy(&t, p + sizeof(hb) + i * sizeof(t), sizeof(t));
        job_t *j = job_by_id(t.job_id);
        if (j && j->state == JOB_RUNNING && j->worker_id == w->id) {
            int64_t peak = j->telem.peak_rss_kb;
            j->telem = t;
            if (peak > j->telem.peak_rss_kb)       // keep the highest value seen
                j->telem.peak_rss_kb = peak;
            if (j->telem.rss_kb > j->telem.peak_rss_kb)
                j->telem.peak_rss_kb = j->telem.rss_kb;
        }
    }
    sched_request();
}

void heartbeat_check(void)
{
    int64_t now = now_ms();

    for (int i = 0; i < g_nworkers; i++) {
        worker_t *w = &g_workers[i];
        if (w->state == WORKER_DEAD)
            continue;
        if (g_last_hb_ms[i] == 0)               // just registered: start the clock
            g_last_hb_ms[i] = now;

        // A worker still taking a large transfer from us counts as heard from
        int64_t last = g_last_hb_ms[i];
        if (w->conn >= 0 && g_conns[w->conn].last_progress_ms > last)
            last = g_conns[w->conn].last_progress_ms;

        // 3 s silent -> 1 missed, 5 s -> 2, 7 s -> 3 (DEAD)
        int64_t silent = now - last - HEARTBEAT_GRACE_MS;
        int missed = silent < 0 ? 0 : (int)(silent / (HEARTBEAT_INTERVAL_S * 1000));
        if (missed == w->missed_heartbeats)
            continue;
        w->missed_heartbeats = missed;

        if (missed >= DEAD_AFTER_MISSES) {
            worker_declare_dead(w, "3 missed heartbeats");
        } else if (missed >= SUSPECT_AFTER_MISSES && w->state == WORKER_ALIVE) {
            worker_mark_suspected(w, "missed heartbeat");
        }
    }
}

void worker_declare_dead(worker_t *w, const char *why)
{
    if (w->state == WORKER_DEAD)
        return;

    char msg[128];
    snprintf(msg, sizeof(msg), "[Event] WARNING: Worker %d DEAD.", w->id);
    notify_worker_users(w, msg);
    worker_set_state(w, WORKER_DEAD, why);

    
    //Stop listening to this worker. Any message it sends later (eg a late JOB_DONE) must not touch jobs we are about to rescue.
    
    if (w->conn >= 0) {
        conn_mark_closing(&g_conns[w->conn]);
        w->conn = -1;
    }

    // Copy the list first: releasing a job edits w->running_jobs
    int32_t ids[MAX_JOBS_PER_WORKER];
    int n = w->nrunning;
    memcpy(ids, w->running_jobs, sizeof(ids[0]) * (size_t)n);

    for (int i = 0; i < n; i++) {
        job_t *j = job_by_id(ids[i]);
        if (!j || j->state != JOB_RUNNING || j->worker_id != w->id)
            continue;

        job_release_from_worker(j);
        j->state = JOB_LOST;     // transient; the log line below covers it

        if (j->attempt >= MAX_ATTEMPTS) {
            log_line("SCHEDULER", "Job %d RUNNING -> LOST -> FAILED_PERMANENT (%d attempts used)",
                     j->id, j->attempt);
            snprintf(j->diagnosis, sizeof(j->diagnosis),
                     "Worker failed on all %d attempts", MAX_ATTEMPTS);
            job_finish(j, JOB_FAILED_PERMANENT,
                       "[Event] Job %d FAILED_PERMANENT (worker failed on all %d attempts).",
                       j->id, MAX_ATTEMPTS);
        } else {
            log_line("SCHEDULER", "Job %d RUNNING -> LOST -> QUEUED (attempt %d failed)",
                     j->id, j->attempt);
            notify_user(j->user, "[Event] Job %d (attempt %d) moved back to QUEUED.",
                        j->id, j->attempt);
            j->attempt++;
            job_requeue(j);
        }
    }

    // Nothing is running there any more
    w->nrunning    = 0;
    w->free_cores  = w->total_cores;
    w->free_ram_mb = w->total_ram_mb;
    w->free_gpu    = w->total_gpu;
    sched_request();
}