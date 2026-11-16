/*
 * scheduler/quota.c  -- OWNER: B (Sec 11)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

void quota_pass_begin(void) {}

bool quota_should_skip(job_t *j)
{
    (void)j;
    return false;
}
