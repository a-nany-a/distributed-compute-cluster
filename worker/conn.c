#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "worker.h"

#include "../common/net.h"
#include "../common/proto.h"
#include "../common/discovery.h"
#include "../common/log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>

static int connect_tcp(const char *ip, uint16_t port)
{
    struct addrinfo hints = {0};
    struct addrinfo *results;

    char port_str[6];
    snprintf(port_str, sizeof(port_str), "%u", port);

    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    int status = getaddrinfo(
        ip,
        port_str,
        &hints,
        &results
    );

    if (status != 0) {
        fprintf(stderr, "getaddrinfo: %s\n", gai_strerror(status));
        return -1;
    }

    int fd = -1;

    for (struct addrinfo *p = results; p != NULL; p = p->ai_next) {

        fd = socket(
            p->ai_family,
            p->ai_socktype,
            p->ai_protocol
        );

        if (fd < 0)
            continue;

        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
          close(fd);
          fd = -1;
          continue;
        }

        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0)
            break;

        close(fd);
        fd = -1;
    }

    freeaddrinfo(results);

    return fd;
}

int worker_connect(
    const worker_config_t *config,
    worker_connection_t *conn
)
{
    conn->fd = -1;
    conn->worker_id = -1;
    conn->draining = false;

    char ip[INET_ADDRSTRLEN];
    uint16_t port;

    const char *scheduler_ip;

    log_line("WORKER", "Looking for scheduler via UDP discovery (port %u)...",
        (unsigned)config->discovery_port);

    if (discover_scheduler(config->discovery_port, ip, sizeof(ip), &port, "WORKER") == 0) {

        scheduler_ip = ip;

        log_line("WORKER", "Scheduler found at %s:%u.", scheduler_ip, port);

    } else {

        if (config->scheduler_ip == NULL) {
            log_line("WORKER", "Discovery failed and no fallback provided.");
            return -1;
        }

        scheduler_ip = config->scheduler_ip;
        port = config->scheduler_port;

        log_line("WORKER", "No discovery reply, using fallback %s:%u", scheduler_ip, port);
    }

    conn->fd = connect_tcp(scheduler_ip, port);

    if (conn->fd < 0) {
        log_line("WORKER", "Failed to connect to scheduler.");
        return -1;
    }

    log_line("WORKER", "Connected to scheduler at %s:%u", scheduler_ip, port);

    snprintf(conn->connected_ip, sizeof(conn->connected_ip), "%s", scheduler_ip);
    conn->connected_port = port;

    return 0;
}

int worker_register(
    const worker_config_t *config,
    worker_connection_t *conn
)
{
    if (conn->fd < 0)
        return -1;

    if (config->cores > INT32_MAX ||
        config->ram_mb > INT32_MAX ||
        config->gpu > INT32_MAX) {

        log_line("WORKER", "Capacity exceeds protocol limits.");
        return -1;
    }

    p_register_t registration = {0};

    registration.cores = (int32_t)config->cores;
    registration.ram_mb = (int32_t)config->ram_mb;
    registration.gpu = (int32_t)config->gpu;

    if (gethostname(registration.hostname, sizeof(registration.hostname)) < 0) {

        snprintf(registration.hostname, sizeof(registration.hostname), "unknown");
    }

    registration.hostname[MAX_HOSTNAME - 1] = '\0';

    if (send_msg(conn->fd, MSG_REGISTER, &registration, sizeof(registration)) < 0) {

        log_line("WORKER", "Failed to send registration.");
        return -1;
    }

    uint32_t type;
    uint32_t len;
    void *payload = NULL;

    if (recv_msg(conn->fd, &type, &payload, &len) < 0) {

        log_line("WORKER", "Failed to receive registration response.");
        return -1;
    }

    if (type != MSG_REGISTER_ACK ||
        len != sizeof(p_register_ack_t)) {

        log_line("WORKER", "Invalid registration response.");

        free(payload);
        return -1;
    }

    p_register_ack_t ack;

    memcpy(&ack, payload, sizeof(ack));
    free(payload);

    conn->worker_id = ack.worker_id;

    char tag[32];

    snprintf(tag, sizeof(tag), "WORKER %d", conn->worker_id);

    log_line(tag,
         "Registered successfully. ID: %d. Capacity: %u Cores, %lluMB RAM, %u GPU.",
         conn->worker_id,
         config->cores,
         (unsigned long long)config->ram_mb,
         config->gpu);

    return 0;
}

int worker_reconnect(
    const worker_config_t *config,
    worker_connection_t *conn
)
{
    const int max_attempts = 5;

    for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        if (worker_drain_requested())
            return -1;

        log_line("WORKER", "Reconnect attempt %d/%d", attempt, max_attempts);

        if (worker_connect(config, conn) < 0)
            conn->fd = -1;

        if (conn->fd >= 0) {
            if (worker_register(config, conn) == 0)
                return 0;

            worker_disconnect(conn);
        }

        if (attempt < max_attempts) {
            struct timespec remaining = { .tv_sec = 2 };

            while (!worker_drain_requested()) {
                if (nanosleep(&remaining, &remaining) == 0)
                    break;
                if (errno != EINTR)
                    return -1;
            }
        }
    }

    return -1;
}

void worker_disconnect(worker_connection_t *conn) {
    if (conn->fd >= 0) {
        close(conn->fd);
        conn->fd = -1;
    }

    conn->worker_id = -1;
}

static int get_cpu_load(void)
{
    double load;

    if (getloadavg(&load, 1) != 1)
        return 0;

    long cores = sysconf(_SC_NPROCESSORS_ONLN);

    if (cores <= 0)
        return 0;

    double percentage = (load / cores) * 100.0;

    if (percentage > 100.0)
        percentage = 100.0;

    if (percentage < 0.0)
        percentage = 0.0;

    return (int)percentage;
}

int worker_send_heartbeat(
    worker_connection_t *conn,
    worker_job_table_t *jobs
)
{
    if (conn->fd < 0)
        return -1;

    p_heartbeat_t heartbeat = {0};

    heartbeat.cpu_load_pct = get_cpu_load();
    heartbeat.draining = conn->draining ? 1 : 0;

    unsigned char payload[sizeof(p_heartbeat_t) + MAX_JOBS_PER_WORKER * sizeof(job_telemetry_t)];

    size_t offset = sizeof(p_heartbeat_t);

    for (size_t i = 0; i < MAX_JOBS_PER_WORKER; i++) {

        worker_job_slot_t *slot = &jobs->slots[i];

        if (!slot->occupied || slot->process.pid <= 0 || slot->process.finished) {
            continue;
        }

        memcpy(payload + offset, &slot->process.telemetry, sizeof(job_telemetry_t));

        offset += sizeof(job_telemetry_t);
        heartbeat.njobs++;
    }

    memcpy(payload, &heartbeat, sizeof(heartbeat));

    return send_msg(conn->fd, MSG_HEARTBEAT, payload, offset);
}