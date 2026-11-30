/*
 * scheduler/cache_track.c  -- OWNER: A (Sec 13)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"
#include <string.h>

void cache_prepare_job(job_t *j)
{
    j->binary_is_file = false;   /* TODO: hash readable files */
    j->binary_hash[0] = '\0';
}

void send_binary_or_cached(job_t *j, worker_t *w) { (void)j; (void)w; }

void handle_cache_inventory(
    conn_t *c,
    const uint8_t *p,
    uint32_t len
)
{
    if (len < sizeof(p_cache_inventory_t))
        return;

    worker_t *w = worker_by_id(c->worker_id);

    if (w == NULL)
        return;

    p_cache_inventory_t inventory;

    memcpy(&inventory, p, sizeof(inventory));

    if (inventory.count < 0 || inventory.count > MAX_CACHED_HASHES)
        return;

    size_t expected = sizeof(inventory) + (size_t)inventory.count * HASH_HEX_LEN;

    if (len != expected)
        return;

    const uint8_t *hashes = p + sizeof(inventory);

    for (int i = 0; i < inventory.count; i++) {

        const char *hash = (const char *)hashes + i * HASH_HEX_LEN;

        if (hash[HASH_HEX_LEN - 1] != '\0' || strspn(hash, "0123456789abcdef") != HASH_HEX_LEN - 1)
            return;
    }

    memset(w->cached, 0, sizeof(w->cached));

    memcpy(w->cached, hashes, (size_t)inventory.count * HASH_HEX_LEN);

    w->ncached = inventory.count;

    sched_request();
}

void handle_cache_miss(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
}
