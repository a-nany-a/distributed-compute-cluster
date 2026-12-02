/*
 * scheduler/cache_track.c  -- OWNER: A (Sec 13)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"
#include "../common/artifact_hash.h"
#include "../common/log.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>

static int read_program(const char *path, uint8_t **bytes, uint32_t *size)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        return -1;

    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        !(st.st_mode & 0111) || st.st_size <= 0 ||
        (uint64_t)st.st_size > MAX_PAYLOAD - sizeof(p_binary_t)) {
        close(fd);
        return -1;
    }

    size_t len = (size_t)st.st_size;
    uint8_t *buf = malloc(len);
    if (!buf) {
        close(fd);
        return -1;
    }

    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, buf + off, len - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            free(buf);
            close(fd);
            return -1;
        }
        off += (size_t)n;
    }

    close(fd);
    *bytes = buf;
    *size = (uint32_t)len;
    return 0;
}

void cache_prepare_job(job_t *j)
{
    j->binary_is_file = false;
    j->binary_hash[0] = '\0';

    uint8_t *bytes;
    uint32_t size;
    if (read_program(j->spec.binary, &bytes, &size) < 0)
        return;

    j->binary_is_file = artifact_hash(bytes, size, j->binary_hash) == 0;
    free(bytes);
}

static int cached_index(const worker_t *w, const char *hash)
{
    for (int i = 0; i < w->ncached; ++i) {
        if (strcmp(w->cached[i], hash) == 0)
            return i;
    }
    return -1;
}

static void send_full_program(job_t *j, worker_t *w)
{
    uint8_t *bytes = NULL;
    uint32_t size = 0;
    char actual_hash[HASH_HEX_LEN];

    if (read_program(j->spec.binary, &bytes, &size) < 0 ||
        artifact_hash(bytes, size, actual_hash) < 0 ||
        strcmp(actual_hash, j->binary_hash) != 0) {
        free(bytes);
        job_release_from_worker(j);
        job_finish(j, JOB_FAILED, "[Event] Job %d FAILED: executable changed or unreadable.", j->id);
        sched_request();
        return;
    }

    p_binary_t header = {0};
    header.job_id = j->id;
    header.size = size;
    memcpy(header.hash, j->binary_hash, sizeof(header.hash));

    const char *slash = strrchr(j->spec.binary, '/');
    const char *name = slash ? slash + 1 : j->spec.binary;
    snprintf(header.name, sizeof(header.name), "%s", name);

    conn_send2(&g_conns[w->conn], MSG_BINARY_DATA, &header, sizeof(header), bytes, size);

    log_line("SCHEDULER", "Job %d: sent %s (%u bytes, sha256 %.8s...) -> Worker %d",j->id, j->spec.binary, size, j->binary_hash, w->id);
    free(bytes);
}

void send_binary_or_cached(job_t *j, worker_t *w)
{
    if (cached_index(w, j->binary_hash) < 0) {
        send_full_program(j, w);
        return;
    }

    p_binary_ref_t ref = { .job_id = j->id };
    memcpy(ref.hash, j->binary_hash, sizeof(ref.hash));
    conn_send(&g_conns[w->conn], MSG_BINARY_CACHED, &ref, sizeof(ref));
    log_line("SCHEDULER", "Job %d: %s already cached (sha256 %.8s...) on Worker %d, not sending",
        j->id, j->spec.binary, j->binary_hash, w->id);
}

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
    if (len != sizeof(p_binary_ref_t))
        return;

    p_binary_ref_t ref;
    memcpy(&ref, p, sizeof(ref));
    worker_t *w = worker_by_id(c->worker_id);
    job_t *j = job_by_id(ref.job_id);

    if (!w || !j || w->conn < 0 || &g_conns[w->conn] != c ||
        j->worker_id != w->id || j->state != JOB_RUNNING ||
        !j->binary_is_file || !artifact_hash_valid(ref.hash) ||
        strcmp(ref.hash, j->binary_hash) != 0)
        return;

    int i = cached_index(w, ref.hash);
    if (i >= 0) {
        --w->ncached;
        if (i != w->ncached)
            memcpy(w->cached[i], w->cached[w->ncached], HASH_HEX_LEN);
    }
    send_full_program(j, w);
}