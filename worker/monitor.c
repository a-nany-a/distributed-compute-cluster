#define _POSIX_C_SOURCE 200809L

#include "worker.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include "../common/net.h"
#include "../common/proto.h"

#include <string.h>

static int forward_output(
    worker_connection_t *conn,
    worker_job_process_t *process,
    const char *buffer,
    size_t length
)
{
    unsigned char payload[sizeof(p_output_t) + 4096];

    if (length > 4096) {
        errno = EINVAL;
        return -1;
    }

    p_output_t header = {
        .job_id = process->job_id
    };

    memcpy(payload, &header, sizeof(header));

    memcpy(payload + sizeof(header), buffer, length);

    if (send_msg(conn->fd, MSG_JOB_OUTPUT, payload, sizeof(header) + length) < 0) {
        return -1;
    }

    process->output_offset += length;

    return 0;
}

int worker_monitor_output(
    worker_connection_t *conn,
    worker_job_process_t *process
)
{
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

        process->output_fd = open(
            path, O_RDONLY | O_NOFOLLOW
        );

        if (process->output_fd < 0) {

            if (errno == ENOENT)
                return 0;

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

            if (errno == EINTR)
                continue;

            return -1;
        }

        if (bytes_read == 0)
            return 0;

        if (forward_output(conn, process, buffer, (size_t)bytes_read) < 0) {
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
