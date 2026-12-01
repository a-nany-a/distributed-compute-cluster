#define _POSIX_C_SOURCE 200809L

#include "worker.h"
#include "../common/net.h"
#include "../common/proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <signal.h>

int worker_prepare_checkpoint(const char *workdir)
{
    char path[256];

    if (snprintf(path, sizeof(path), "%s/checkpoint", workdir) >= (int)sizeof(path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    if (mkdir(path, 0700) < 0)
        return -1;

    return 0;
}

int worker_poll_checkpoint(
    worker_connection_t *conn,
    worker_job_process_t *process
)
{
    char path[256];

    if (snprintf(path, sizeof(path), "%s/checkpoint", process->workdir) >= (int)sizeof(path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    int dirfd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);

    if (dirfd < 0)
        return errno == ENOENT ? 0 : -1;

    int fd = openat(dirfd, "state", O_RDONLY | O_NOFOLLOW | O_NONBLOCK);

    close(dirfd);

    if (fd < 0)
        return errno == ENOENT ? 0 : -1;

    struct stat st;

    if (fstat(fd, &st) < 0) {
        close(fd);
        return -1;
    }

    if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > CHECKPOINT_MAX) {
        close(fd);
        errno = EINVAL;
        return -1;
    }

#ifdef __APPLE__
    struct timespec modified = st.st_mtimespec;
#else
    struct timespec modified = st.st_mtim;
#endif

    if (process->checkpoint_seen &&
        modified.tv_sec == process->checkpoint_mtime.tv_sec &&
        modified.tv_nsec == process->checkpoint_mtime.tv_nsec) {  
        close(fd);
        return 0;
    }

    unsigned char payload[
        sizeof(p_checkpoint_t) + CHECKPOINT_MAX
    ];

    p_checkpoint_t checkpoint = {0};

    checkpoint.job_id = process->job_id;
    checkpoint.seq = process->checkpoint_seq + 1;
    checkpoint.size = (uint32_t)st.st_size;

    size_t received = 0;

    while (received < checkpoint.size) {

        ssize_t n = read(fd, payload + sizeof(checkpoint) + received, checkpoint.size - received);

        if (n < 0 && errno == EINTR)
            continue;

        if (n <= 0) {
            close(fd);
            return -1;
        }

        received += (size_t)n;
    }

    close(fd);

    memcpy(payload, &checkpoint, sizeof(checkpoint));

    if (send_msg(conn->fd, MSG_CHECKPOINT_DATA, payload, sizeof(checkpoint) + checkpoint.size) < 0) {
        return -1;
    }

    process->checkpoint_seen = true;
    process->checkpoint_mtime = modified;
    process->checkpoint_seq = checkpoint.seq;

    return 0;
}

static bool deadline_reached(
    const struct timespec *deadline,
    const struct timespec *now
)
{
    return now->tv_sec > deadline->tv_sec || (now->tv_sec == deadline->tv_sec && now->tv_nsec >= deadline->tv_nsec);
}

int worker_begin_migration(worker_job_process_t *p)
{
    if (!p || p->pid <= 0) {
        errno = EINVAL;
        return -1;
    }
    if (p->finished || p->migrating || p->kill_reason != KILL_NONE)
        return 0;

    int state = worker_poll_job(p);
    if (state < 0)
        return -1;
    if (state == 1 || p->kill_reason != KILL_NONE)
        return 0;

    struct timespec deadline;
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) < 0)
        return -1;
    deadline.tv_sec += MIGRATE_GRACE_S;

    if (kill(p->pid, SIGTERM) < 0)
        return errno == ESRCH ? 0 : -1;

    p->kill_reason = KILL_MIGRATE;
    p->migrating = true;
    p->migration_deadline = deadline;
    return 0;
}

int worker_check_migration(worker_job_process_t *p)
{
    if (!p->migrating || p->finished || p->migration_kill_sent)
        return 0;

    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return -1;
    if (!deadline_reached(&p->migration_deadline, &now))
        return 0;

    if (kill(p->pid, SIGKILL) < 0 && errno != ESRCH)
        return -1;

    p->migration_kill_sent = true;
    return 0;
}