#define _POSIX_C_SOURCE 200809L

#include "cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

#include "../common/proto.h"
#include "../common/net.h"

int cache_init(worker_cache_t *cache)
{
    memset(cache, 0, sizeof(*cache));

    const char *dir = getenv("OSN_CACHE_DIR");

    if (dir == NULL || *dir == '\0')
        dir = "cache";

    if (snprintf(cache->directory, sizeof(cache->directory), "%s", dir) >= (int)sizeof(cache->directory)) {

        errno = ENAMETOOLONG;
        return -1;
    }

    cache->limit_bytes = (uint64_t)DEFAULT_CACHE_MB * 1024 * 1024;

    const char *limit = getenv("OSN_CACHE_SIZE_MB");
    if (limit != NULL) {

        char *end = NULL;

        errno = 0;

        unsigned long long mb = strtoull(limit, &end, 10);

        if (*limit == '-' || errno != 0 || end == limit || *end != '\0' || mb == 0 || mb > UINT64_MAX / (1024ULL * 1024)) {
            errno = EINVAL;
            return -1;
        }

        cache->limit_bytes = mb * 1024ULL * 1024;
    }

    if (mkdir(cache->directory, 0700) < 0) {

        if (errno != EEXIST)
            return -1;

        struct stat st;

        if (lstat(cache->directory, &st) < 0)
            return -1;

        if (!S_ISDIR(st.st_mode)) {
            errno = ENOTDIR;
            return -1;
        }
    }
    return 0;
}

cache_entry_t *cache_find(
    worker_cache_t *cache,
    const char *hash
)
{
    for (size_t i = 0; i < MAX_CACHED_HASHES; i++) {
        cache_entry_t *entry = &cache->entries[i];

        if (entry->occupied && strcmp(entry->hash, hash) == 0) {
            return entry;
        }
    }

    return NULL;
}

void cache_touch(
    worker_cache_t *cache,
    cache_entry_t *entry
)
{
    entry->last_used = ++cache->access_counter;
}

int cache_record(
    worker_cache_t *cache,
    const char *hash,
    uint64_t size
)
{
    if (strlen(hash) != HASH_HEX_LEN - 1 || strspn(hash, "0123456789abcdef") != HASH_HEX_LEN - 1) {
        errno = EINVAL;
        return -1;
    }

    cache_entry_t *existing = cache_find(cache, hash);

    if (existing != NULL) {
        cache_touch(cache, existing);
        return 0;
    }

    if (size > cache->limit_bytes || cache->total_bytes > cache->limit_bytes - size) {
        errno = ENOSPC;
        return -1;
    }

    for (size_t i = 0; i < MAX_CACHED_HASHES; i++) {

        cache_entry_t *entry = &cache->entries[i];

        if (!entry->occupied) {

            memset(entry, 0, sizeof(*entry));

            entry->occupied = true;
            entry->size = size;

            memcpy(entry->hash, hash, HASH_HEX_LEN);

            cache_touch(cache, entry);

            cache->count++;
            cache->total_bytes += size;

            return 0;
        }
    }

    errno = ENOSPC;

    return -1;
}

cache_entry_t *cache_lru_victim(
    worker_cache_t *cache,
    const char *protected_hash
)
{
    cache_entry_t *victim = NULL;

    for (size_t i = 0; i < MAX_CACHED_HASHES; i++) {

        cache_entry_t *entry = &cache->entries[i];

        if (!entry->occupied)
            continue;

        if (entry->references > 0)
            continue;

        if (protected_hash != NULL && strcmp(entry->hash, protected_hash) == 0)
            continue;

        if (victim == NULL || entry->last_used < victim->last_used) {
            victim = entry;
        }
    }

    return victim;
}

int cache_forget(
    worker_cache_t *cache,
    const char *hash
)
{
    cache_entry_t *entry = cache_find(cache, hash);

    if (entry == NULL) {
        errno = ENOENT;
        return -1;
    }

    if (entry->references > 0) {
        errno = EBUSY;
        return -1;
    }

    cache->total_bytes -= entry->size;
    cache->count--;

    memset(entry, 0, sizeof(*entry));

    return 0;
}

int cache_send_inventory(
    worker_connection_t *conn,
    const worker_cache_t *cache
)
{
    unsigned char payload[sizeof(p_cache_inventory_t) + MAX_CACHED_HASHES * HASH_HEX_LEN];

    p_cache_inventory_t inventory = {0};

    size_t offset = sizeof(inventory);

    for (size_t i = 0; i < MAX_CACHED_HASHES; i++) {
        const cache_entry_t *entry = &cache->entries[i];

        if (!entry->occupied)
            continue;

        memcpy(payload + offset, entry->hash, HASH_HEX_LEN);
        offset += HASH_HEX_LEN;

        inventory.count++;
    }

    memcpy(payload, &inventory, sizeof(inventory));

    return send_msg(conn->fd, MSG_CACHE_INVENTORY, payload, (uint32_t)offset);
}