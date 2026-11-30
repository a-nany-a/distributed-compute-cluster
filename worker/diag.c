#define _POSIX_C_SOURCE 200809L

#include "worker.h"

#include <stdio.h>
#include <signal.h>
#include <sys/wait.h>

void worker_diagnose_job(
    const worker_job_process_t *process,
    char *buffer,
    size_t size
)
{
    switch (process->kill_reason) {

        case KILL_TIMEOUT:
            snprintf(buffer, size, "Wall-clock timeout exceeded (%d s limit).", process->time_limit_sec);
            return;

        case KILL_MEMORY:
            snprintf(buffer, size, "Memory limit exceeded (%d MB limit).", process->ram_limit_mb);
            return;

        case KILL_CANCEL:
            snprintf(buffer, size, "Cancelled by user.");
            return;

        case KILL_PREEMPT:
            snprintf(buffer, size, "Preempted by higher priority job.");
            return;

        case KILL_MIGRATE:
            snprintf(buffer, size, "Job migrated.");
            return;

        case KILL_DISCONNECT:
            snprintf(buffer, size, "Scheduler connection lost.");
            return;

        default:
            break;
    }

    int status = process->wait_status;

    if (WIFEXITED(status)) {

        int code = WEXITSTATUS(status);

        switch (code) {

            case 0:
                snprintf(buffer, size, "Completed successfully.");
                break;

            case 126:
                snprintf(buffer, size, "Job execution setup failed.");
                break;

            case 127:
                snprintf(buffer, size, "Command not found or could not start.");
                break;

            default:
                snprintf(buffer, size, "Exited with code %d.", code);
                break;
        }

        return;
    }

    if (WIFSIGNALED(status)) {

        int sig = WTERMSIG(status);

        switch (sig) {

            case SIGSEGV:
                snprintf(buffer, size, "Terminated by SIGSEGV (Segmentation fault).");
                break;

            case SIGFPE:
                snprintf(buffer, size, "Terminated by SIGFPE (Floating point exception).");
                break;

            case SIGABRT:
                snprintf(buffer, size, "Terminated by SIGABRT (Aborted).");
                break;

            case SIGXCPU:
                snprintf(buffer, size, "CPU time limit exceeded.");
                break;

            case SIGKILL:
                snprintf(buffer, size, "Terminated by SIGKILL.");
                break;

            default:
                snprintf(buffer, size, "Terminated by signal %d.", sig);
                break;
        }

        return;
    }

    snprintf(buffer, size, "Unknown process termination status.");
}