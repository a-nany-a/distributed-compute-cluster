#ifndef WORKER_CACHE_H
#define WORKER_CACHE_H

#include "worker.h"

typedef struct {
    bool occupied;

    char hash[HASH_HEX_LEN];

    uint64_t size;
    uint64_t last_used;

    unsigned int references;
} cache_entry_t;

typedef struct worker_cache{
    cache_entry_t entries[MAX_CACHED_HASHES];

    size_t count;

    uint64_t total_bytes;
    uint64_t limit_bytes;
    uint64_t access_counter;

    char directory[512];
} worker_cache_t;

int cache_init(worker_cache_t *cache);

cache_entry_t *cache_find(
    worker_cache_t *cache,
    const char *hash
);

void cache_touch(
    worker_cache_t *cache,
    cache_entry_t *entry
);

int cache_record(
    worker_cache_t *cache,
    const char *hash,
    uint64_t size
);

cache_entry_t *cache_lru_victim(
    worker_cache_t *cache,
    const char *protected_hash
);

int cache_forget(
    worker_cache_t *cache,
    const char *hash
);

int cache_send_inventory(
    worker_connection_t *conn,
    const worker_cache_t *cache
);

int cache_store(worker_cache_t *, const char *, const uint8_t *, size_t);
int cache_acquire(worker_cache_t *, const char *, char *, size_t);
void cache_release(worker_cache_t *, const char *);
int cache_scan(worker_cache_t *);

#endif