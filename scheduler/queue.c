/*
 * scheduler/queue.c  -- bounded queue, capacity QUEUE_CAPACITY (Sec 4A)
 */
#include "sched.h"

int queue_push(job_t *j, bool force)
{
    (void)j; (void)force;
    /* TODO: return -1 (QUEUE_FULL) when full unless force is true. */
    return -1;
}

void queue_remove(job_t *j) { (void)j; /* TODO */ }
int  queue_count(void)      { return 0; /* TODO */ }
