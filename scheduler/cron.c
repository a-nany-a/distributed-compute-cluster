/*
 * scheduler/cron.c  -- OWNER: B (Sec 12)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

void cron_on_submit(conn_t *c, const job_spec_t *spec)
{
    (void)spec;
    p_submit_resp_t r = { RES_ERROR, 0, 0, 0 };
    conn_send2(c, MSG_SUBMIT_RESP, &r, sizeof(r), "-every not implemented yet", 26);
}

void cron_tick(void) {}

void handle_crons(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "crons not implemented yet");
}

void handle_cancel_cron(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "cancel-cron not implemented yet");
}
