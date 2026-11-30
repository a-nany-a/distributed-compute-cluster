#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sched.h"
#include "hooks.h"
#include "log.h"

static cron_template_t templates[MAX_JOBS + 1];
static int32_t last_template_id;

static time_t clock_seconds(void)
{
    struct timespec now;
    return clock_gettime(CLOCK_MONOTONIC, &now) == 0 ? now.tv_sec : time(NULL);
}

static void inject(cron_template_t *template, time_t now)
{
    job_spec_t spec = template->spec;
    spec.every_sec = 0;
    job_t *job = NULL;
    char reason[128];
    int32_t run = template->runs + 1;
    if (job_enqueue_new(&spec, template->user, -1, template->id, run, &job,
                        reason, sizeof(reason)) != RES_OK) {
        /* Retry on the next tick if the queue or job table could not admit it. */
        return;
    }
    template->runs = run;
    template->next_due = now + template->spec.every_sec;
    notify_user(template->user, "[Event] Cron %d injected Job %d (run #%d).",
                template->id, job->id, run);
}

void cron_on_submit(conn_t *c, const job_spec_t *spec)
{
    if (last_template_id >= MAX_JOBS) {
        const char message[] = "Cron template table is full\n";
        p_submit_resp_t response = { .result = RES_ERROR };
        conn_send2(c, MSG_SUBMIT_RESP, &response, sizeof(response),
                   message, sizeof(message) - 1);
        return;
    }

    time_t now = clock_seconds();
    int32_t id = ++last_template_id;
    cron_template_t *template = &templates[id];
    template->id = id;
    template->owner_conn = -1;
    template->spec = *spec;
    template->next_due = now;
    template->active = true;
    snprintf(template->user, sizeof(template->user), "%s", c->user);

    p_submit_resp_t response = { .result = RES_OK, .cron_id = id };
    conn_send(c, MSG_SUBMIT_RESP, &response, sizeof(response));
    log_line("SCHEDULER", "Client '%s' registered Cron %d every %d seconds",
             c->user, id, spec->every_sec);
    inject(template, now);
}

void cron_tick(void)
{
    time_t now = clock_seconds();
    for (int32_t i = 1; i <= last_template_id; ++i)
        if (templates[i].active && templates[i].next_due <= now)
            inject(&templates[i], now);
}

void handle_crons(conn_t *c, const uint8_t *p, uint32_t len)
{
    (void)p;
    if (len != 0) {
        conn_send_result(c, MSG_REPLY, RES_BAD_ARGS, "Malformed crons request\n");
        return;
    }
    size_t capacity = 128 + (size_t)last_template_id * (MAX_PATH_LEN + MAX_USERNAME + 96);
    char *text = malloc(capacity);
    if (!text) {
        conn_send_result(c, MSG_REPLY, RES_ERROR, "Could not format cron list\n");
        return;
    }
    size_t used = 0;
    for (int32_t i = 1; i <= last_template_id; ++i) {
        const cron_template_t *template = &templates[i];
        if (!template->active)
            continue;
        int n = snprintf(text + used, capacity - used, "Cron %d: every %ds, runs: %d, user: %s, command: %s\n",
                         template->id, template->spec.every_sec, template->runs,
                         template->user, template->spec.binary);
        if (n < 0 || (size_t)n >= capacity - used) {
            free(text);
            conn_send_result(c, MSG_REPLY, RES_ERROR, "Cron list too large\n");
            return;
        }
        used += (size_t)n;
    }

    if (used > 0) {
        p_result_t reply = { RES_OK };
        conn_send2(c, MSG_REPLY, &reply, sizeof(reply), text, (uint32_t)used);
    } else {
        conn_send_result(c, MSG_REPLY, RES_OK, "No active cron templates.\n");
    }
    free(text);
}

void handle_cancel_cron(conn_t *c, const uint8_t *p, uint32_t len)
{
    p_cron_ref_t ref;
    if (len != sizeof(ref)) {
        conn_send_result(c, MSG_REPLY, RES_BAD_ARGS, "Malformed cancel-cron request\n");
        return;
    }
    memcpy(&ref, p, sizeof(ref));
    if (ref.cron_id < 1 || ref.cron_id > last_template_id) {
        conn_send_result(c, MSG_REPLY, RES_NOT_FOUND, "Unknown cron %d\n", ref.cron_id);
        return;
    }
    if (!templates[ref.cron_id].active) {
        conn_send_result(c, MSG_REPLY, RES_BAD_STATE, "Cron %d is already cancelled\n", ref.cron_id);
        return;
    }

    templates[ref.cron_id].active = false;
    log_line("SCHEDULER", "Client '%s' cancelled Cron %d", c->user, ref.cron_id);
    conn_send_result(c, MSG_REPLY, RES_OK, "Cancelled cron %d\n", ref.cron_id);
}