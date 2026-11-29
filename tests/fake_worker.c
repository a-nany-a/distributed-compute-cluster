/*
 * Stand-in for the real worker, for testing the scheduler alone.
 * Registers, sends heartbeats every 2 s, and "runs" jobs:
 *   - binary containing "fail"  -> reports FAILED (exit code 1)
 *   - binary containing "long"  -> never finishes (for rescue tests)
 *   - binary containing "ckpt"  -> never finishes, sends a checkpoint
 *                                  "counter=N" every 2 s (migration tests)
 *   - anything else             -> reports COMPLETED after 2 s
 * MSG_KILL_JOB is answered at once with JOB_DONE carrying that reason.
 * MSG_MIGRATE_JOB sends one last checkpoint, then JOB_DONE (KILL_MIGRATE).
 * A checkpoint sent with JOB_ASSIGN is printed, and "ckpt" jobs resume
 * counting from it.
 *
 * Build: gcc -Wall -Icommon -o build/fake_worker tests/fake_worker.c
 * Run:   ./build/fake_worker 127.0.0.1 8080 4 2048 0
 * Pause it with Ctrl+Z (or kill -STOP <pid>) to simulate a closed lid.
 */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "proto.h"

#define MAXJ 64

static int send_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n > 0) {
        ssize_t k = send(fd, p, n, 0);
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int recv_all(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n > 0) {
        ssize_t k = recv(fd, p, n, 0);
        if (k <= 0)
            return -1;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int send_msg(int fd, uint32_t type, const void *p, uint32_t len)
{
    msg_hdr_t h = { htonl(type), htonl(len) };
    if (send_all(fd, &h, sizeof(h)) < 0)
        return -1;
    return len ? send_all(fd, p, len) : 0;
}

// Reads one message; payload is malloc'd (caller frees). Returns length or -1.
static int recv_msg(int fd, uint32_t *type, uint8_t **payload)
{
    msg_hdr_t h;
    if (recv_all(fd, &h, sizeof(h)) < 0)
        return -1;
    *type = ntohl(h.type);
    uint32_t len = ntohl(h.len);
    *payload = malloc(len + 1);
    if (len && recv_all(fd, *payload, len) < 0)
        return -1;
    return (int)len;
}

static void send_done(int fd, int32_t id, int ok, int reason, const char *diag)
{
    p_job_done_t d;
    memset(&d, 0, sizeof(d));
    d.job_id = id;
    d.exited_normally = 1;
    d.exit_code = ok ? 0 : 1;
    d.kill_reason = reason;
    d.peak_rss_kb = 1024;
    snprintf(d.diagnosis, sizeof(d.diagnosis), "%s", diag);
    send_msg(fd, MSG_JOB_DONE, &d, sizeof(d));
}

// Sends "counter=N" as this job's checkpoint
static void send_ckpt(int fd, int32_t id, int counter)
{
    char state[64];
    int n = snprintf(state, sizeof(state), "counter=%d", counter);
    uint8_t buf[sizeof(p_checkpoint_t) + 64];
    p_checkpoint_t cp = { id, 0, (uint32_t)n };
    memcpy(buf, &cp, sizeof(cp));
    memcpy(buf + sizeof(cp), state, (size_t)n);
    send_msg(fd, MSG_CHECKPOINT_DATA, buf, (uint32_t)(sizeof(cp) + (size_t)n));
}

int main(int argc, char **argv)
{
    if (argc < 6) {
        fprintf(stderr, "usage: %s <ip> <port> <cores> <ram_mb> <gpu>\n", argv[0]);
        return 1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(atoi(argv[2])) };
    inet_pton(AF_INET, argv[1], &a.sin_addr);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        perror("connect");
        return 1;
    }

    p_register_t r;
    memset(&r, 0, sizeof(r));
    r.cores = atoi(argv[3]);
    r.ram_mb = atoi(argv[4]);
    r.gpu = atoi(argv[5]);
    snprintf(r.hostname, sizeof(r.hostname), "fake");
    send_msg(fd, MSG_REGISTER, &r, sizeof(r));

    uint32_t type;
    uint8_t *p;
    if (recv_msg(fd, &type, &p) < 0 || type != MSG_REGISTER_ACK) {
        fprintf(stderr, "no REGISTER_ACK\n");
        return 1;
    }
    p_register_ack_t ack;
    memcpy(&ack, p, sizeof(ack));
    free(p);
    printf("[FAKE WORKER %d] Registered.\n", ack.worker_id);
    fflush(stdout);

    int32_t ids[MAXJ];
    time_t finish_at[MAXJ];     // 0 = never
    int fail[MAXJ];
    int ckpt[MAXJ];             // 1 = sends checkpoints
    int counter[MAXJ];          // the "progress" a ckpt job saves
    int last_assigned = -1;     // slot of the most recent JOB_ASSIGN
    int njobs = 0;
    time_t next_hb = 0;

    for (;;) {
        time_t now = time(NULL);
        if (now >= next_hb) {
            p_heartbeat_t hb = { 5, njobs, 0, 0 };
            send_msg(fd, MSG_HEARTBEAT, &hb, sizeof(hb));
            next_hb = now + HEARTBEAT_INTERVAL_S;
            for (int i = 0; i < njobs; i++) {
                if (!ckpt[i])
                    continue;
                counter[i] += 2;
                send_ckpt(fd, ids[i], counter[i]);
            }
        }
        for (int i = 0; i < njobs; i++) {
            if (finish_at[i] && now >= finish_at[i]) {
                printf("[FAKE WORKER %d] Job %d %s\n", ack.worker_id, ids[i],
                       fail[i] ? "failed" : "completed");
                send_done(fd, ids[i], !fail[i], KILL_NONE,
                          fail[i] ? "Exited with code 1" : "");
                ids[i] = ids[--njobs]; finish_at[i] = finish_at[njobs];
                ckpt[i] = ckpt[njobs]; counter[i] = counter[njobs];
                fail[i] = fail[njobs]; i--;
            }
        }

        struct pollfd pfd = { fd, POLLIN, 0 };
        if (poll(&pfd, 1, 200) <= 0)
            continue;
        if (recv_msg(fd, &type, &p) < 0) {
            printf("[FAKE WORKER %d] Scheduler closed connection.\n", ack.worker_id);
            return 0;
        }
        if (type == MSG_JOB_ASSIGN && njobs < MAXJ) {
            p_job_assign_t ja;
            memcpy(&ja, p, sizeof(ja));
            ids[njobs] = ja.job_id;
            fail[njobs] = strstr(ja.spec.binary, "fail") != NULL;
            finish_at[njobs] = strstr(ja.spec.binary, "long") ? 0 : now + 2;
            ckpt[njobs] = strstr(ja.spec.binary, "ckpt") != NULL;
            counter[njobs] = 0;
            if (ckpt[njobs])
                finish_at[njobs] = 0;       // ckpt jobs never finish on their own
            last_assigned = njobs;
            njobs++;
            printf("[FAKE WORKER %d] Job %d ASSIGNED (%s, attempt %d)\n",
                   ack.worker_id, ja.job_id, ja.spec.binary, ja.attempt);
        } else if (type == MSG_KILL_JOB) {
            p_kill_job_t k;
            memcpy(&k, p, sizeof(k));
            for (int i = 0; i < njobs; i++) {
                if (ids[i] == k.job_id) {
                    printf("[FAKE WORKER %d] Job %d killed (reason %d)\n",
                           ack.worker_id, k.job_id, k.reason);
                    send_done(fd, k.job_id, 0, k.reason, "Killed by scheduler");
                    ids[i] = ids[--njobs]; finish_at[i] = finish_at[njobs];
                    fail[i] = fail[njobs];
                    ckpt[i] = ckpt[njobs]; counter[i] = counter[njobs];
                    break;
                }
            }
        } else if (type == MSG_MIGRATE_JOB) {
            p_job_ref_t m;
            memcpy(&m, p, sizeof(m));
            for (int i = 0; i < njobs; i++) {
                if (ids[i] == m.job_id) {
                    printf("[FAKE WORKER %d] Job %d migrating away at counter=%d\n",
                           ack.worker_id, m.job_id, counter[i]);
                    if (ckpt[i])
                        send_ckpt(fd, ids[i], counter[i]);   // final checkpoint (SIGTERM)
                    send_done(fd, m.job_id, 0, KILL_MIGRATE, "Migrated");
                    ids[i] = ids[--njobs]; finish_at[i] = finish_at[njobs];
                    fail[i] = fail[njobs];
                    ckpt[i] = ckpt[njobs]; counter[i] = counter[njobs];
                    break;
                }
            }
        } else if (type == MSG_CHECKPOINT_DATA) {
            p_checkpoint_t cp;
            memcpy(&cp, p, sizeof(cp));
            printf("[FAKE WORKER %d] Job %d received checkpoint #%u: %.*s\n",
                   ack.worker_id, cp.job_id, cp.seq, (int)cp.size, (char *)p + sizeof(cp));
            if (last_assigned >= 0 && last_assigned < njobs && ids[last_assigned] == cp.job_id)
                sscanf((char *)p + sizeof(cp), "counter=%d", &counter[last_assigned]);
        } else {
            printf("[FAKE WORKER %d] Got message type %u\n", ack.worker_id, type);
        }
        fflush(stdout);
        free(p);
    }
}