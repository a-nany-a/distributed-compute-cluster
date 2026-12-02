#define _POSIX_C_SOURCE 200809L

#include "worker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>

#ifdef __APPLE__
#include <libproc.h>
#endif

#ifdef __linux__

static int collect_linux_telemetry(
    worker_job_process_t *process,
    job_telemetry_t *telemetry
)
{
    char path[128];
    char buffer[4096];

    snprintf(path, sizeof(path), "/proc/%d/stat", process->pid);

    FILE *file = fopen(path, "r");

    if (file == NULL)
        return -1;

    if (fgets(buffer, sizeof(buffer), file) == NULL) {
        fclose(file);
        return -1;
    }

    fclose(file);

    char *end = strrchr(buffer, ')');

    if (end == NULL)
        return -1;

    int64_t minflt = 0;
    int64_t majflt = 0;
    int64_t utime = 0;
    int64_t stime = 0;

    char *saveptr = NULL;

    char *token = strtok_r(
        end + 1, " ", &saveptr
    );

    int field = 3;

    while (token != NULL) {

        switch (field) {

            case 10:
                minflt = strtoll(token, NULL, 10);
                break;

            case 12:
                majflt = strtoll(token, NULL, 10);
                break;

            case 14:
                utime = strtoll(token, NULL, 10);
                break;

            case 15:
                stime = strtoll(token, NULL, 10);
                break;
        }

        if (field == 15)
            break;

        field++;
        token = strtok_r(NULL, " ", &saveptr);
    }

    if (field < 15 || token == NULL)
        return -1;

    long ticks = sysconf(_SC_CLK_TCK);

    if (ticks <= 0)
        return -1;

    telemetry->page_faults = minflt + majflt;

    telemetry->cpu_time_ms = (utime + stime) * 1000 / ticks;

    snprintf(path, sizeof(path), "/proc/%d/statm", process->pid);

    file = fopen(path, "r");

    if (file == NULL)
        return -1;

    unsigned long total_pages;
    unsigned long resident_pages;

    int result = fscanf(file, "%lu %lu", &total_pages, &resident_pages);

    fclose(file);

    if (result != 2)
        return -1;

    long page_size = sysconf(_SC_PAGESIZE);

    if (page_size <= 0)
        return -1;

    telemetry->rss_kb = (int64_t)resident_pages * page_size / 1024;

    return 0;
}

#endif

#ifdef __APPLE__

static int collect_macos_telemetry(
    worker_job_process_t *process,
    job_telemetry_t *telemetry
)
{
    struct proc_taskinfo info;

    int result = proc_pidinfo(process->pid, PROC_PIDTASKINFO, 0, &info, sizeof(info));

    if (result != sizeof(info))
        return -1;

    telemetry->rss_kb = info.pti_resident_size / 1024;

    telemetry->page_faults = info.pti_faults;

    telemetry->cpu_time_ms = (info.pti_total_user + info.pti_total_system) / 1000000;

    return 0;
}

#endif

int worker_collect_telemetry(
    worker_job_process_t *process
)
{
    if (process == NULL ||
        process->pid <= 0 ||
        process->finished) {

        errno = EINVAL;
        return -1;
    }

    job_telemetry_t telemetry = {0};

    telemetry.job_id = process->job_id;

#ifdef __linux__

    if (collect_linux_telemetry(process, &telemetry) < 0) {
        return -1;
    }

#elif defined(__APPLE__)

    if (collect_macos_telemetry(process, &telemetry) < 0) {
        return -1;
    }

#else

    errno = ENOSYS;
    return -1;

#endif

    telemetry.peak_rss_kb = process->telemetry.peak_rss_kb;

    if (telemetry.rss_kb > telemetry.peak_rss_kb) {
        telemetry.peak_rss_kb = telemetry.rss_kb;
    }

    process->telemetry = telemetry;

    return 0;
}

int worker_check_memory(
    worker_job_process_t *process
)
{
    if (process->finished || process->pid <= 0 || process->kill_reason != KILL_NONE) {
        return 0;
    }

#ifdef __APPLE__
    // macOS ignores RLIMIT_AS, so kill as soon as resident memory goes over -ram
    int64_t limit_kb =
        (int64_t)process->ram_limit_mb * 1024;
#else
    /*
     * Linux: RLIMIT_AS makes malloc() fail instead of killing the job, and
     * code + libraries count towards that limit, so a job runs out of memory
     * before its RSS reaches -ram. Treat 90% of -ram as "out of memory".
     */
    int64_t limit_kb =
        (int64_t)process->ram_limit_mb * 1024 * 9 / 10;
#endif

    if (process->telemetry.rss_kb > limit_kb) {

        if (kill(process->pid, SIGKILL) < 0) {
            if (errno == ESRCH)
                return 0;
            return -1;
        }

        process->kill_reason = KILL_MEMORY;
    }

    return 0;
}