/*
 * scheduler/choose.c  -- OWNER: B (Sec 4D), A adds cache criteria (Sec 13)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

worker_t *choose_worker(job_t *j, worker_t **cands, int n)
{
    (void)j;
    return n > 0 ? cands[0] : NULL;
}
