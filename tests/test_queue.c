/*
 * tests/test_queue.c
 *
 * Standalone test for scheduler/queue.c.
 * Build: gcc -Wall -Wextra -Icommon -Ischeduler -o build/test_queue \
 *            tests/test_queue.c scheduler/queue.c common/log.c
 */
#include <stdio.h>

#include "../scheduler/sched.h"

int main(void)
{
    static job_t jobs[QUEUE_CAPACITY + 5];
    int ok = 1;

    for (int i = 0; i < QUEUE_CAPACITY; i++)
        if (queue_push(&jobs[i], false) != 0) {
            ok = 0;
            printf("push %d failed\n", i);
        }

    if (queue_push(&jobs[QUEUE_CAPACITY], false) != -1) {
        ok = 0;
        printf("1025th normal push should fail\n");
    }
    if (queue_push(&jobs[QUEUE_CAPACITY], true) != 0) {
        ok = 0;
        printf("forced push should succeed\n");
    }
    if (queue_count() != QUEUE_CAPACITY + 1) {
        ok = 0;
        printf("count wrong: %d\n", queue_count());
    }

    queue_push(&jobs[5], false);    // duplicate
    if (queue_count() != QUEUE_CAPACITY + 1) {
        ok = 0;
        printf("duplicate was added\n");
    }

    queue_remove(&jobs[500]);
    if (queue_count() != QUEUE_CAPACITY) {
        ok = 0;
        printf("remove failed\n");
    }

    static job_t *snap[QUEUE_CAPACITY * 2];
    int n = queue_snapshot(snap, QUEUE_CAPACITY * 2);
    for (int i = 0; i < n; i++)
        if (snap[i] == &jobs[500]) {
            ok = 0;
            printf("removed job still present\n");
        }

    printf(ok ? "ALL QUEUE TESTS PASSED\n" : "SOME TESTS FAILED\n");
    return !ok;
}