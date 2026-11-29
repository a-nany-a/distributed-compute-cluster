/*
 * scheduler/logstore.c  -- OWNER: B (Sec 6)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

void handle_job_output(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
}

void handle_logs(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "logs not implemented yet");
}

void handle_logs_follow(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "logs -f not implemented yet");
}

void handle_logs_unfollow(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
}

void logstore_job_finished(job_t *j) { (void)j; }
void logstore_drop_conn(conn_t *c)   { (void)c; }
