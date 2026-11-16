/*
 * scheduler/client_handlers.c  -- OWNER: B (Sec 3, 5C)
 * Stub committed with the scheduler skeleton. Only the owner edits
 * this file from now on. Signatures are in hooks.h.
 */
#include "sched.h"
#include "hooks.h"

void handle_nodes(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "nodes not implemented yet");
}

void handle_status(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "status not implemented yet");
}

void handle_cancel(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "cancel not implemented yet");
}
