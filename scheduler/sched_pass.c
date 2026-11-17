/*
 * scheduler/sched_pass.c  -- the scheduling pass (Sec 4B, "Order of
 * Scheduling Decisions")
 */
#include "sched.h"
#include "hooks.h"

void sched_pass(void)
{
    /* TODO: quota_pass_begin(); aging; order; for each QUEUED job:
     * preempt hold -> quota_should_skip -> match -> choose_worker ->
     * send JOB_ASSIGN, checkpoint, send_binary_or_cached; else preempt /
     * FIFO break. */
}
