#define _POSIX_C_SOURCE 200809L

#include "cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include "../common/artifact_hash.h"
#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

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

static int cache_path(const worker_cache_t *c, const char *hash, char *path, size_t size)
{
    if (!artifact_hash_valid(hash)) {
        errno = EINVAL;
        return -1;
    }
    int n = snprintf(path, size, "%s/%s", c->directory, hash);
    if (n < 0 || (size_t)n >= size) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}

static int verified_size(const char *path, const char *expected, uint64_t *size)
{
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (uint64_t)st.st_size > MAX_PAYLOAD) {
        close(fd);
        errno = EINVAL;
        return -1;
    }

    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1;
    unsigned char buf[8192], digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;

    while (ok) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
            continue;
        if (n == 0)
            break;
        ok = n > 0 && EVP_DigestUpdate(ctx, buf, (size_t)n) == 1;
    }
    if (ok)
        ok = EVP_DigestFinal_ex(ctx, digest, &length) == 1 && length == 32;

    EVP_MD_CTX_free(ctx);
    close(fd);

    char hex[HASH_HEX_LEN];
    if (ok) {
        for (unsigned i = 0; i < length; ++i)
            snprintf(hex + 2 * i, 3, "%02x", (unsigned)digest[i]);
        ok = strcmp(hex, expected) == 0;
    }
    if (!ok) {
        errno = EINVAL;
        return -1;
    }
    *size = (uint64_t)st.st_size;
    return 0;
}

static int make_room(worker_cache_t *c, uint64_t incoming)
{
    if (incoming > c->limit_bytes) {
        errno = ENOSPC;
        return -1;
    }

    while (c->count >= MAX_CACHED_HASHES ||
           c->total_bytes > c->limit_bytes - incoming) {
        cache_entry_t *v = cache_lru_victim(c, NULL);
        if (!v) {
            errno = ENOSPC;
            return -1;
        }

        char path[640];
        if (cache_path(c, v->hash, path, sizeof(path)) < 0 ||
            (unlink(path) < 0 && errno != ENOENT))
            return -1;

        if (cache_forget(c, v->hash) < 0)
            return -1;
    }
    return 0;
}

int cache_store(worker_cache_t *c, const char *hash, const uint8_t *bytes, size_t size)
{
    char actual[HASH_HEX_LEN], target[640], temp[640];

    if (size == 0 || cache_path(c, hash, target, sizeof(target)) < 0 ||
        artifact_hash(bytes, size, actual) < 0 || strcmp(actual, hash) != 0) {
        errno = EINVAL;
        return -1;
    }

    cache_entry_t *old = cache_find(c, hash);
    if (!old && make_room(c, size) < 0)
        return -1;

    snprintf(temp, sizeof(temp), "%s/.incoming-XXXXXX", c->directory);
    int fd = mkstemp(temp);
    if (fd < 0)
        return -1;

    size_t off = 0;
    int ok = 1;
    while (off < size) {
        ssize_t n = write(fd, bytes + off, size - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            ok = 0;
            break;
        }
        off += (size_t)n;
    }

    if (ok && fchmod(fd, 0700) < 0)
        ok = 0;
    if (close(fd) < 0)
        ok = 0;
    if (!ok || rename(temp, target) < 0) {
        int saved = errno;
        unlink(temp);
        errno = saved;
        return -1;
    }

    return cache_record(c, hash, size);
}

int cache_acquire(worker_cache_t *c, const char *hash, char *path, size_t cap)
{
    if (cache_path(c, hash, path, cap) < 0)
        return -1;

    cache_entry_t *entry = cache_find(c, hash);
    uint64_t size;
    if (!entry || verified_size(path, hash, &size) < 0 || size != entry->size) {
        errno = ENOENT;
        return -1;
    }
    ++entry->references;
    cache_touch(c, entry);
    return 0;
}

void cache_release(worker_cache_t *c, const char *hash)
{
    cache_entry_t *entry = cache_find(c, hash);
    if (entry && entry->references > 0)
        --entry->references;
}

int cache_scan(worker_cache_t *c)
{
    DIR *dir = opendir(c->directory);
    if (!dir)
        return -1;

    int rc = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        const char *hash = ent->d_name;
        if (strlen(hash) != 64 || !artifact_hash_valid(hash))
            continue;

        char path[640];
        uint64_t size;
        if (cache_path(c, hash, path, sizeof(path)) < 0 ||
            verified_size(path, hash, &size) < 0)
            continue;

        if (size > c->limit_bytes) {
            if (unlink(path) < 0) {
                rc = -1;
                break;
            }
            continue;
        }

        if (cache_find(c, hash))
            continue;
        if (make_room(c, size) < 0 || cache_record(c, hash, size) < 0) {
            rc = -1;
            break;
        }
    }
    closedir(dir);
    return rc;
}