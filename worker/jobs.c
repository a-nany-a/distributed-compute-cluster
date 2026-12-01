#include "worker.h"

#include <string.h>
#include <errno.h>
#include "../common/proto.h"
#include "../common/net.h"
#include "../common/log.h"
#include "../common/artifact_hash.h"

#include <stdio.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <stdarg.h>
#include "cache.h"

void worker_jobs_init(worker_job_table_t *table)
{
    memset(table, 0, sizeof(*table));
}

worker_job_process_t *worker_jobs_find(
    worker_job_table_t *table,
    int32_t job_id
)
{
    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; i++) {

        worker_job_slot_t *slot = &table->slots[i];

        if (slot->occupied &&
            slot->process.job_id == job_id) {

            return &slot->process;
        }
    }

    return NULL;
}

worker_job_process_t *worker_jobs_add(
    worker_job_table_t *table,
    int32_t job_id
)
{
    if (job_id <= 0) {
        errno = EINVAL;
        return NULL;
    }

    if (worker_jobs_find(table, job_id) != NULL) {
        errno = EEXIST;
        return NULL;
    }

    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; i++) {

        worker_job_slot_t *slot = &table->slots[i];

        if (!slot->occupied) {

            memset(&slot->process, 0, sizeof(slot->process));

            slot->process.job_id = job_id;
            slot->process.output_fd = -1;

            slot->occupied = true;
            table->count++;

            return &slot->process;
        }
    }

    errno = ENOSPC;
    return NULL;
}

int worker_jobs_remove(
    worker_job_table_t *table,
    int32_t job_id
)
{
    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; i++) {

        worker_job_slot_t *slot = &table->slots[i];

        if (slot->occupied &&
            slot->process.job_id == job_id) {

            if (slot->process.pid > 0 &&
                !slot->process.finished) {
                errno = EBUSY;
                return -1;
            }

            worker_close_output(&slot->process);

            if (slot->pinned_hash[0])
                cache_release(table->cache, slot->pinned_hash);
            free(slot->restore_data);

            memset(slot, 0, sizeof(*slot));

            table->count--;

            return 0;
        }
    }

    errno = ENOENT;
    return -1;
}

static void job_log(const worker_connection_t *conn, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void job_log(const worker_connection_t *conn, const char *fmt, ...)
{
    char tag[32];
    char message[512];
    va_list args;

    snprintf(tag, sizeof(tag), "WORKER %d", conn->worker_id);

    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    log_line(tag, "%s", message);
}

static int report_start_failure(
    worker_connection_t *conn,
    int32_t job_id,
    const char *reason
)
{
    p_job_done_t done = {0};

    job_log(conn, "Job %d FAILED to start: %s", job_id, reason);

    done.job_id = job_id;
    done.exited_normally = 1;
    done.exit_code = 1;

    snprintf(done.diagnosis, sizeof(done.diagnosis), "%s", reason);

    return send_msg(conn->fd, MSG_JOB_DONE, &done,sizeof(done));
}

static worker_job_slot_t *find_slot(worker_job_table_t *jobs, int32_t id)
{
    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; ++i)
        if (jobs->slots[i].occupied && jobs->slots[i].process.job_id == id)
            return &jobs->slots[i];
    return NULL;
}

static int fail_pending(
    worker_connection_t *conn, 
    worker_job_table_t *jobs,    
    worker_job_slot_t *s, 
    const char *reason)
{
    int32_t id = s->assignment.job_id;
    if (worker_jobs_remove(jobs, id) < 0)
        return -1;
    return report_start_failure(conn, id, reason);
}

static int start_if_ready(
    worker_connection_t *conn, 
    worker_job_table_t *jobs,         
    worker_job_slot_t *s)
{
    if (s->waiting_binary || s->waiting_checkpoint || s->process.pid > 0)
        return 0;

    const char *source = s->binary_source[0] ? s->binary_source : NULL;
    if (worker_start_job(s->assignment.job_id, &s->assignment.spec,
                     source, &s->process, s->assignment.has_checkpoint != 0,
                     s->restore_data, s->restore_len) < 0)
    return fail_pending(conn, jobs, s, "Could not start or restore job");

    job_log(conn, "Job %d ASSIGNED, forking... (pid %d%s)",
        s->assignment.job_id,
        (int)s->process.pid,
        s->assignment.has_checkpoint ? ", restored from checkpoint" : "");

    free(s->restore_data);
    s->restore_data = NULL;
    s->restore_len = 0;
    return 0;
}

int worker_handle_checkpoint(worker_connection_t *conn, worker_job_table_t *jobs, const void *payload, uint32_t len)
{
    p_checkpoint_t cp;
    if (len < sizeof(cp))
        return -1;
    memcpy(&cp, payload, sizeof(cp));

    if (cp.size > CHECKPOINT_MAX || cp.size != len - sizeof(cp))
        return -1;

    worker_job_slot_t *s = find_slot(jobs, cp.job_id);
    if (!s || !s->waiting_checkpoint || s->process.pid > 0)
        return -1;

    if (cp.size) {
        s->restore_data = malloc(cp.size);
        if (!s->restore_data)
            return fail_pending(conn, jobs, s, "Could not stage checkpoint");

        memcpy(s->restore_data, (const uint8_t *)payload + sizeof(cp), cp.size);
    }

    s->restore_len = cp.size;
    s->waiting_checkpoint = false;
    return start_if_ready(conn, jobs, s);
}

int worker_handle_assignment(
    worker_connection_t *conn, 
    worker_job_table_t *jobs,         
    const void *payload, 
    uint32_t len)
{
    p_job_assign_t a;
    if (len != sizeof(a))
        return -1;
    memcpy(&a, payload, sizeof(a));

    if (a.job_id <= 0 || find_slot(jobs, a.job_id))
        return -1;

    if (!memchr(a.spec.binary, '\0', sizeof(a.spec.binary)) ||
        !a.spec.binary[0] || a.has_checkpoint > 1 ||
        (a.binary_mode != BIN_BY_NAME && a.binary_mode != BIN_FOLLOWS) ||
        (a.binary_mode == BIN_FOLLOWS && !artifact_hash_valid(a.hash)))
        return report_start_failure(conn, a.job_id, "Invalid assignment");

    if (!worker_jobs_add(jobs, a.job_id))
        return report_start_failure(conn, a.job_id, "No free job slot");

    worker_job_slot_t *s = find_slot(jobs, a.job_id);
    s->assignment = a;
    s->waiting_binary = a.binary_mode == BIN_FOLLOWS;
    s->waiting_checkpoint = a.has_checkpoint != 0;
    return start_if_ready(conn, jobs, s);
}

int worker_handle_binary(
    worker_connection_t *conn, 
    worker_job_table_t *jobs,
    uint32_t type, 
    const void *payload, 
    uint32_t len)
{
    p_binary_ref_t ref = {0};
    const uint8_t *bytes = NULL;
    uint32_t size = 0;

    if (type == MSG_BINARY_CACHED) {
        if (len != sizeof(ref))
            return -1;
        memcpy(&ref, payload, sizeof(ref));
    } else if (type == MSG_BINARY_DATA) {
        p_binary_t h;
        if (len < sizeof(h))
            return -1;
        memcpy(&h, payload, sizeof(h));
        if (h.size != len - sizeof(h))
            return -1;

        ref.job_id = h.job_id;
        memcpy(ref.hash, h.hash, sizeof(ref.hash));
        bytes = (const uint8_t *)payload + sizeof(h);
        size = h.size;
    } else {
        return -1;
    }

    worker_job_slot_t *s = find_slot(jobs, ref.job_id);
    if (!s || !s->waiting_binary || !artifact_hash_valid(ref.hash) ||
        strcmp(ref.hash, s->assignment.hash) != 0)
        return -1;

    if (bytes && cache_store(jobs->cache, ref.hash, bytes, size) < 0) {
        if (cache_send_inventory(conn, jobs->cache) < 0)
            return -1;
        return fail_pending(conn, jobs, s, "Could not verify or store executable");
    }

    if (cache_acquire(jobs->cache, ref.hash, s->binary_source, sizeof(s->binary_source)) < 0) {
        s->binary_source[0] = '\0';
        if (bytes)
            return fail_pending(conn, jobs, s, "Stored executable unavailable");
        return send_msg(conn->fd, MSG_CACHE_MISS, &ref, sizeof(ref));
    }

    memcpy(s->pinned_hash, ref.hash, sizeof(s->pinned_hash));
    s->waiting_binary = false;

    if (bytes && cache_send_inventory(conn, jobs->cache) < 0)
        return -1;

    return start_if_ready(conn, jobs, s);
}

static int report_job_done(
    worker_connection_t *conn,
    worker_job_process_t *process
)
{
    p_job_done_t done = {0};

    done.job_id = process->job_id;

    if (WIFEXITED(process->wait_status)) {
        done.exited_normally = 1;
        done.exit_code = WEXITSTATUS(process->wait_status);

    } else if (WIFSIGNALED(process->wait_status)) {
        done.term_signal = WTERMSIG(process->wait_status);

        if (done.term_signal == SIGXCPU && process->kill_reason == KILL_NONE) {
            process->kill_reason = KILL_TIMEOUT;
        }
    }

    done.kill_reason = process->kill_reason;
    done.peak_rss_kb = process->telemetry.peak_rss_kb;
    done.cpu_time_ms = process->telemetry.cpu_time_ms;

    worker_diagnose_job(process, done.diagnosis, sizeof(done.diagnosis));

    if (done.kill_reason == KILL_PREEMPT || done.kill_reason == KILL_MIGRATE || done.kill_reason == KILL_CANCEL) {
        job_log(conn, "Job %d stopped (%s)", done.job_id, done.diagnosis);
    } else if (done.exited_normally && done.exit_code == 0) {
        job_log(conn, "Job %d COMPLETED", done.job_id);
    } else {
        job_log(conn, "Job %d FAILED. Diagnosis: %s", done.job_id, done.diagnosis);
    }

    return send_msg(conn->fd, MSG_JOB_DONE, &done, sizeof(done));
}

int worker_check_jobs(
    worker_connection_t *conn,
    worker_job_table_t *jobs
)
{
    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; i++) {

        worker_job_slot_t *slot = &jobs->slots[i];

        if (!slot->occupied)
            continue;

        worker_job_process_t *process =
            &slot->process;

        if (process->pid <= 0)
            continue;

        int status = worker_poll_job(process);

        if (status < 0)
            return -1;

        if (status == 0 && worker_check_migration(process) < 0)
            return -1;

        if (status == 0) {
            if (worker_collect_telemetry(process) == 0) {
                if (worker_check_memory(process) < 0)
                    return -1;
            }
        }

        if (worker_monitor_output(conn, process) < 0)
            return -1;

        if (worker_poll_checkpoint(conn, process) < 0) {
            int saved = errno;
            log_line("WORKER", "Checkpoint for Job %d failed: %s", process->job_id, strerror(saved));

            if (saved == EPIPE || saved == ECONNRESET || saved == ENOTCONN || saved == ETIMEDOUT) {
                errno = saved;
                return -1;
            }
        }

        if (status == 0)
            continue;

        if (report_job_done(conn, process) < 0)
            return -1;

        if (worker_cleanup_job(process) < 0) {
            log_line("WORKER", "Cleanup failed for Job %d: %s", process->job_id, strerror(errno));
        }
        int32_t job_id = process->job_id;

        if (worker_jobs_remove(jobs, job_id) < 0)
            return -1;
    }

    return 0;
}

int worker_handle_kill(
    worker_job_table_t *jobs,
    const void *payload,
    uint32_t len
)
{
    if (len != sizeof(p_kill_job_t)) {
        errno = EINVAL;
        return -1;
    }

    p_kill_job_t request;

    memcpy(&request, payload, sizeof(request));

    if (request.reason != KILL_CANCEL &&
        request.reason != KILL_PREEMPT) {

        errno = EINVAL;
        return -1;
    }

    worker_job_process_t *process = worker_jobs_find(jobs, request.job_id);

    if (process == NULL) {
        errno = ENOENT;
        return -1;
    }

    return worker_terminate_job(process, (kill_reason_t)request.reason);
}

int worker_cleanup_all_jobs(worker_job_table_t *jobs)
{
    int result = 0;

    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; ++i) {
        worker_job_slot_t *slot = &jobs->slots[i];
        if (!slot->occupied)
            continue;

        worker_job_process_t *p = &slot->process;

        if (p->pid > 0 && !p->finished) {
            int status;
            pid_t reaped;

            /* Check for an already-finished child before signalling it. */
            do {
                reaped = waitpid(p->pid, &status, WNOHANG);
            } while (reaped < 0 && errno == EINTR);

            if (reaped == 0) {
                if (kill(p->pid, SIGKILL) < 0 && errno != ESRCH) {
                    perror("kill disconnected job");
                    result = -1;
                    continue;
                }

                p->kill_reason = KILL_DISCONNECT;

                do {
                    reaped = waitpid(p->pid, &status, 0);
                } while (reaped < 0 && errno == EINTR);
            }

            if (reaped < 0) {
                perror("waitpid disconnected job");
                result = -1;
                continue;
            }

            p->wait_status = status;
            p->finished = true;
        }

        if (p->workdir_created && worker_cleanup_job(p) < 0) {
            perror("clean up disconnected job");
            result = -1;
        }

        if (worker_jobs_remove(jobs, p->job_id) < 0) {
            perror("remove disconnected job slot");
            result = -1;
        }
    }

    return result;
}