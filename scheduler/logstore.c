#include <stdlib.h>
#include <string.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

typedef struct {
    uint8_t *bytes;
    size_t end;
    size_t length;
} output_buffer_t;

static output_buffer_t output[MAX_JOBS + 1];
static int32_t following[MAX_CONNS];

static void send_chunk(conn_t *c, int32_t job_id, const uint8_t *bytes, size_t n)
{
    if (n == 0)
        return;
    p_output_t header = { job_id };
    conn_send2(c, MSG_LOG_CHUNK, &header, sizeof(header), bytes, (uint32_t)n);
}

static void remember(output_buffer_t *buffer, const uint8_t *bytes, size_t n)
{
    if (!buffer->bytes) {
        buffer->bytes = malloc(OUTPUT_KEEP_BYTES);
        if (!buffer->bytes)
            return;
    }
    if (n >= OUTPUT_KEEP_BYTES) {
        memcpy(buffer->bytes, bytes + n - OUTPUT_KEEP_BYTES, OUTPUT_KEEP_BYTES);
        buffer->end = 0;
        buffer->length = OUTPUT_KEEP_BYTES;
        return;
    }
    size_t first = OUTPUT_KEEP_BYTES - buffer->end;
    if (first > n)
        first = n;
    memcpy(buffer->bytes + buffer->end, bytes, first);
    memcpy(buffer->bytes, bytes + first, n - first);
    buffer->end = (buffer->end + n) % OUTPUT_KEEP_BYTES;
    buffer->length += n;
    if (buffer->length > OUTPUT_KEEP_BYTES)
        buffer->length = OUTPUT_KEEP_BYTES;
}

static void send_history(conn_t *c, int32_t job_id)
{
    const output_buffer_t *buffer = &output[job_id];
    if (!buffer->length)
        return;
    size_t start = (buffer->end + OUTPUT_KEEP_BYTES - buffer->length) % OUTPUT_KEEP_BYTES;
    size_t first = OUTPUT_KEEP_BYTES - start;
    if (first > buffer->length)
        first = buffer->length;
    send_chunk(c, job_id, buffer->bytes + start, first);
    send_chunk(c, job_id, buffer->bytes, buffer->length - first);
}

void handle_job_output(conn_t *c, const uint8_t *p, uint32_t len)
{
    p_output_t header;
    if (len <= sizeof(header))
        return;
    memcpy(&header, p, sizeof(header));
    job_t *job = job_by_id(header.job_id);
    if (!job || job->state != JOB_RUNNING || job->worker_id != c->worker_id)
        return;

    const uint8_t *bytes = p + sizeof(header);
    size_t n = len - sizeof(header);
    remember(&output[job->id], bytes, n);
    for (int i = 0; i < MAX_CONNS; ++i)
        if (following[i] == job->id)
            send_chunk(&g_conns[i], job->id, bytes, n);
}

static job_t *log_request(conn_t *c, const uint8_t *p, uint32_t len, bool follow)
{
    p_job_ref_t ref;
    if (len != sizeof(ref)) {
        conn_send_result(c, MSG_REPLY, RES_BAD_ARGS, "Malformed logs request\n");
        return NULL;
    }
    memcpy(&ref, p, sizeof(ref));
    job_t *job = job_by_id(ref.job_id);
    if (!job) {
        conn_send_result(c, MSG_REPLY, RES_NOT_FOUND, "Unknown job %d\n", ref.job_id);
        if (follow) {
            p_result_t result = { RES_NOT_FOUND };
            conn_send2(c, MSG_LOG_END, &ref, sizeof(ref), &result, sizeof(result));
        }
    }
    return job;
}

void handle_logs(conn_t *c, const uint8_t *p, uint32_t len)
{
    job_t *job = log_request(c, p, len, false);
    if (!job)
        return;
    log_line("SCHEDULER", "Client '%s' requested Job %d logs", c->user, job->id);
    if (output[job->id].length)
        send_history(c, job->id);
    else
        conn_send_result(c, MSG_REPLY, RES_OK, "Job %d has no output yet\n", job->id);
}

void handle_logs_follow(conn_t *c, const uint8_t *p, uint32_t len)
{
    int index = conn_index(c);
    following[index] = 0;
    job_t *job = log_request(c, p, len, true);
    if (!job)
        return;
    log_line("SCHEDULER", "Client '%s' following Job %d logs", c->user, job->id);
    send_history(c, job->id);
    if (job_state_is_terminal(job->state)) {
        p_job_ref_t ref = { job->id };
        conn_send(c, MSG_LOG_END, &ref, sizeof(ref));
        return;
    }
    following[index] = job->id;
}

void handle_logs_unfollow(conn_t *c, const uint8_t *p, uint32_t len)
{
    p_job_ref_t ref;
    if (len != sizeof(ref))
        return;
    memcpy(&ref, p, sizeof(ref));
    int index = conn_index(c);
    if (following[index] == ref.job_id) {
        following[index] = 0;
        log_line("SCHEDULER", "Client '%s' unfollowed Job %d logs", c->user, ref.job_id);
    }
}

void logstore_job_finished(job_t *job)
{
    p_job_ref_t ref = { job->id };
    for (int i = 0; i < MAX_CONNS; ++i) {
        if (following[i] == job->id) {
            following[i] = 0;
            conn_send(&g_conns[i], MSG_LOG_END, &ref, sizeof(ref));
        }
    }
}

void logstore_drop_conn(conn_t *c)
{
    following[conn_index(c)] = 0;
}