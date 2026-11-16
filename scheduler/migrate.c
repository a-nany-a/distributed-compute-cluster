/*
 * scheduler/migrate.c  (Sec 14)  -- M4
 */
#include "sched.h"

void handle_migrate(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p; (void)len;
    conn_send_result(c, MSG_REPLY, RES_ERROR, "migrate not implemented yet");
}

void handle_checkpoint(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)c; (void)p; (void)len;
    /* TODO (M4): store latest checkpoint in job_t. */
}
