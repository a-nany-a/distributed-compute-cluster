#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "sched.h"
#include "hooks.h"

static int add_dep(job_t *job, int32_t id)
{
    for (int i = 0; i < job->ndeps; ++i)
        if (job->deps[i] == id)
            return 0;
    if (job->ndeps == MAX_DEPS)
        return -1;
    job->deps[job->ndeps++] = id;
    return 0;
}

int deps_on_submit(job_t *job, char *err, size_t errlen)
{
    const char *part = job->spec.depends_on;
    if (!*part)
        return 0;

    for (;;) {
        bool group = *part == 'g';
        if (group)
            ++part;
        if (!isdigit((unsigned char)*part))
            goto bad_format;
        char *end;
        errno = 0;
        long id = strtol(part, &end, 10);
        if (errno == ERANGE || id < 1 || id > INT32_MAX ||
            (*end != ',' && *end != '\0'))
            goto bad_format;

        if (group) {
            bool found = false;
            for (int32_t i = 1; i <= g_last_job_id; ++i) {
                const job_t *member = g_jobs[i];
                if (!member || member->spec.group != id)
                    continue;
                found = true;
                if (add_dep(job, i) < 0)
                    goto too_many;
            }
            if (!found) {
                snprintf(err, errlen, "Unknown dependency group g%ld", id);
                return -1;
            }
        } else {
            if (!job_by_id((int32_t)id)) {
                snprintf(err, errlen, "Unknown dependency job %ld", id);
                return -1;
            }
            if (add_dep(job, (int32_t)id) < 0)
                goto too_many;
        }

        if (!*end)
            break;
        part = end + 1;
    }
    for (int i = 0; i < job->ndeps; ++i) {
        if (job_by_id(job->deps[i])->state != JOB_COMPLETED) {
            job->state = JOB_WAITING;
            break;
        }
    }
    return 0;

bad_format:
    snprintf(err, errlen, "Expected a comma-separated list of job and group IDs");
    return -1;
too_many:
    snprintf(err, errlen, "At most %d distinct dependencies are supported", MAX_DEPS);
    return -1;
}

void deps_check_waiting(job_t *job)
{
    if (!job || job->state != JOB_WAITING)
        return;

    bool all_completed = true;
    for (int i = 0; i < job->ndeps; ++i) {
        const job_t *dep = job_by_id(job->deps[i]);
        if (dep && dep->state != JOB_COMPLETED && job_state_is_terminal(dep->state)) {
            job_finish(job, JOB_CANCELLED,
                       "[Event] Job %d WAITING -> CANCELLED (dependency Job %d %s).",
                       job->id, dep->id, job_state_str(dep->state));
            return;
        }
        if (!dep || dep->state != JOB_COMPLETED)
            all_completed = false;
    }
    if (!all_completed)
        return;

    if (queue_push(job, true) < 0) {
        job_finish(job, JOB_FAILED, "[Event] Job %d failed to enter the queue.", job->id);
        return;
    }
    job_set_state(job, JOB_QUEUED);
    job->queued_since = time(NULL);
    notify_user(job->user, "[Event] Job %d WAITING -> QUEUED (dependencies satisfied).",
                job->id);
    sched_request();
}

void on_job_terminal(job_t *job)
{
    static bool propagating;
    if (propagating)
        return;

    /* A dependency can only point to an earlier submission. Ascending IDs
       propagate a failed dependency through the whole chain in one pass. */
    propagating = true;
    for (int32_t id = job->id + 1; id <= g_last_job_id; ++id)
        deps_check_waiting(g_jobs[id]);
    propagating = false;
}