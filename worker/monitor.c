#define _POSIX_C_SOURCE 200809L

#include "worker.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

static int forward_output(
    worker_job_process_t *process,
    const char *buffer,
    ssize_t length
) {
    ssize_t offset = 0;

    while (offset < length) {
        ssize_t written = write(
            STDOUT_FILENO,
            buffer + offset,
            (size_t)(length - offset)
        );

        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        if (written == 0) {
            errno = EIO;
            return -1;
        }

        offset += written;
        process->output_offset += written;
    }

    return 0;
}

int worker_monitor_output(worker_job_process_t *process) {
    if (process == NULL || process->pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (process->output_fd < 0) {
        char path[128];

        if (snprintf(
                path,
                sizeof(path),
                "%s/output.log",
                process->workdir
            ) >= (int)sizeof(path)) {
            errno = ENAMETOOLONG;
            return -1;
        }

        process->output_fd = open(path, O_RDONLY);

        if (process->output_fd < 0) {
            if (errno == ENOENT) {
                return 0;
            }

            return -1;
        }
    }

    char buffer[4096];

    while (1) {
        ssize_t bytes_read = pread(
            process->output_fd,
            buffer,
            sizeof(buffer),
            process->output_offset
        );

        if (bytes_read < 0) {
            if (errno == EINTR) {
                continue;
            }

            return -1;
        }

        if (bytes_read == 0) {
            return 0;
        }

        if (forward_output(process, buffer, bytes_read) < 0) {
            return -1;
        }
    }
}

void worker_close_output(worker_job_process_t *process) {
    if (process == NULL) {
        return;
    }

    if (process->output_fd >= 0) {
        close(process->output_fd);
        process->output_fd = -1;
    }
}
