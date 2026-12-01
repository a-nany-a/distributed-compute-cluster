#include "worker.h"

#include <string.h>
#include <errno.h>
#include "../common/proto.h"
#include "../common/net.h"
#include "../common/log.h"

#include <stdio.h>
#include <signal.h>
#include <sys/wait.h>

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

            memset(slot, 0, sizeof(*slot));

            table->count--;

            return 0;
        }
    }

    errno = ENOENT;
    return -1;
}

static worker_job_slot_t *find_slot(worker_job_table_t *jobs, int32_t id)
{
    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; ++i) {
        worker_job_slot_t *s = &jobs->slots[i];
        if (s->occupied && s->process.job_id == id)
            return s;
    }
    return NULL;
}

static int report_start_failure(
    worker_connection_t *conn,
    int32_t job_id,
    const char *reason
)
{
    p_job_done_t done = {0};

    done.job_id = job_id;
    done.exited_normally = 1;
    done.exit_code = 1;

    snprintf(done.diagnosis, sizeof(done.diagnosis), "%s", reason);

    return send_msg(conn->fd, MSG_JOB_DONE, &done,sizeof(done));
}

int worker_handle_assignment(
    worker_connection_t *conn,
    worker_job_table_t *jobs,
    const void *payload,
    uint32_t len
)
{
    if (len != sizeof(p_job_assign_t)) {
        errno = EINVAL;
        return -1;
    }

    p_job_assign_t assignment;

    memcpy(&assignment, payload,
           sizeof(assignment));

    assignment.spec.binary[MAX_PATH_LEN - 1] = '\0';

    if (assignment.binary_mode != BIN_BY_NAME ||
        assignment.has_checkpoint) {

        return report_start_failure(
            conn,
            assignment.job_id,
            "Binary transfer or checkpoint not yet supported"
        );
    }

    return 0;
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

        if (status == 0) {
            if (worker_collect_telemetry(process) == 0) {
                if (worker_check_memory(process) < 0)
                    return -1;
            }
        }

        if (worker_monitor_output(conn, process) < 0)
            return -1;

        if (worker_poll_checkpoint(conn, process) < 0) {
            log_line("WORKER", "Failed to collect checkpoint for Job %d", process->job_id);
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