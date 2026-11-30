#include "worker.h"

#include <string.h>
#include <errno.h>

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