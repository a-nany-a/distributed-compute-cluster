/*
 The set of QUEUED jobs (Sec 4A). Holds pointers into the job table.
 Normal submits are limited to QUEUE_CAPACITY (1024); jobs the
 scheduler requeues itself (rescue, preemption, migration) are forced in and never dropped. 
 Order doesn't matter here: sched_pass sorts the jobs on every pass.
 */


#include <stdlib.h>
#include "sched.h"
#include "log.h"

static job_t **q_items = NULL;  //array of pointers to QUEUED jobs 
static int     q_count = 0;     //how many are in it right now      
static int     q_cap   = 0;     //how big the array currently is   

// Make the array bigger: 1024 first, then double
static int grow(void){
    int ncap = q_cap ? q_cap * 2 : QUEUE_CAPACITY;
    job_t **n = realloc(q_items, (size_t)ncap * sizeof(*n));
    if (!n)
        return -1;
    q_items = n;
    q_cap = ncap;
    return 0;
}

int queue_push(job_t *j, bool force){
    //Already in the queue? Don't add it twice. 
    for (int i = 0; i < q_count; i++)
        if (q_items[i] == j)
            return 0;

    //The 1024 rule applies only to normal submits.
    if (!force && q_count >= QUEUE_CAPACITY)
        return -1;

    if (q_count == q_cap && grow() < 0)
        return -1;          //out of memory: should never happen 

    q_items[q_count++] = j;
    return 0;
}

void queue_remove(job_t *j){
    for (int i = 0; i < q_count; i++) {
        if (q_items[i] == j) {
            q_items[i] = q_items[q_count - 1];   //move last into the hole
            q_count--;
            return;
        }
    }
}

int queue_count(void){
    return q_count;
}

int queue_snapshot(job_t **out, int max){
    int n = q_count < max ? q_count : max;
    for (int i = 0; i < n; i++)
        out[i] = q_items[i];
    return n;
}








