/*
 * scheduler/deps.c  -- OWNER: B (Sec 8)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

int deps_on_submit(job_t *j, char *err, size_t errlen)
{
    (void)j; (void)err; (void)errlen;
    return 0;   /* no dependency support yet: job goes straight to QUEUED */
}

void on_job_terminal(job_t *j) { (void)j; }
