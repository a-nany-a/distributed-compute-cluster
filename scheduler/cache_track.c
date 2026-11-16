/*
 * scheduler/cache_track.c  -- OWNER: A (Sec 13)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

void cache_prepare_job(job_t *j)
{
    j->binary_is_file = false;   /* TODO: hash readable files */
    j->binary_hash[0] = '\0';
}

void send_binary_or_cached(job_t *j, worker_t *w) { (void)j; (void)w; }

void handle_cache_inventory(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
}

void handle_cache_miss(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
}
