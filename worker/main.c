#define _POSIX_C_SOURCE 200809L

#include "worker.h"
#include "cache.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <poll.h>

#include "../common/net.h"
#include "../common/proto.h"
#include "../common/log.h"
#include "../common/discovery.h"

static void usage(const char *program) {
    fprintf(stderr,
        "Usage: %s [<scheduler_ip> <scheduler_port>] "
        "-cores <num> -ram <MB> [-gpu <num>] "
        "[-discovery-port <port>]\n",
        program
    );
}

static bool parse_uint(const char *str, uint64_t *value) {
    char *end;

    if (str == NULL || *str == '\0' || *str == '-') {
        return false;
    }

    errno = 0;
    unsigned long long parsed = strtoull(str, &end, 10);

    if (errno != 0 || *end != '\0') {
        return false;
    }

    *value = (uint64_t)parsed;
    return true;
}

static bool parse_port(const char *str, uint16_t *port) {
    uint64_t value;

    if (!parse_uint(str, &value) || value == 0 || value > 65535) {
        return false;
    }

    *port = (uint16_t)value;
    return true;
}

static long get_available_cores(void) {
    return sysconf(_SC_NPROCESSORS_ONLN);
}

static uint64_t get_available_ram_mb(void) {
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);

    if (pages <= 0 || page_size <= 0) {
        return 0;
    }

    uint64_t p = (uint64_t)pages;
    uint64_t s = (uint64_t)page_size;

    if (p > UINT64_MAX / s) {
        return 0;
    }

    uint64_t total_bytes = p * s;

    return total_bytes / (1024ULL * 1024ULL);
}

static bool parse_args(
    int argc,
    char **argv,
    worker_config_t *config
) {
    bool cores_set = false;
    bool ram_set = false;

    uint64_t value;

    config->scheduler_ip = NULL;
    config->scheduler_port = 0;

    config->cores = 0;
    config->ram_mb = 0;
    config->gpu = 0;

    config->discovery_port = DEFAULT_DISCOVERY_PORT;

    int i = 1;

    if (i < argc && argv[i][0] != '-') {
        if (i + 1 >= argc || argv[i + 1][0] == '-') {
            return false;
        }

        config->scheduler_ip = argv[i];

        if (!parse_port(argv[i + 1], &config->scheduler_port)) {
            return false;
        }

        i += 2;
    }

    while (i < argc) {
        if (strcmp(argv[i], "-cores") == 0) {
            if (cores_set || i + 1 >= argc ||
                !parse_uint(argv[i + 1], &value) ||
                value == 0 || value > UINT_MAX) {
                return false;
            }

            config->cores = (unsigned int)value;
            cores_set = true;
            i += 2;
        }

        else if (strcmp(argv[i], "-ram") == 0) {
            if (ram_set || i + 1 >= argc ||
                !parse_uint(argv[i + 1], &value) ||
                value == 0) {
                return false;
            }

            config->ram_mb = value;
            ram_set = true;
            i += 2;
        }

        else if (strcmp(argv[i], "-gpu") == 0) {
            if (i + 1 >= argc ||
                !parse_uint(argv[i + 1], &value) ||
                value > UINT_MAX) {
                return false;
            }

            config->gpu = (unsigned int)value;
            i += 2;
        }

        else if (strcmp(argv[i], "-discovery-port") == 0) {
            if (i + 1 >= argc ||
                !parse_port(argv[i + 1], &config->discovery_port)) {
                return false;
            }

            i += 2;
        }

        else {
            return false;
        }
    }

    return cores_set && ram_set;
}

static void warn_if_not_running_as_root(void)
{
    if (geteuid() != 0) {
        fprintf(stderr,
            "[WORKER] Warning: Running without root privileges.\n"
            "[WORKER] Jobs will run without privilege dropping.\n"
        );
    }
}

enum {
    WORKER_LOOP_ERROR = -1,
    WORKER_LOOP_DRAINED = 0,
    WORKER_LOOP_DISCONNECTED = 1
};

static int worker_event_loop(
    worker_connection_t *conn,
    worker_job_table_t *jobs
)
{
    char tag[32];

    snprintf(tag, sizeof(tag),
             "WORKER %d", conn->worker_id);

    struct pollfd pfds[2] = {
        {
            .fd = conn->fd,
            .events = POLLIN
        },
        {
            .fd = STDIN_FILENO,
            .events = POLLIN
        }
    };

    log_line(tag, "Heartbeat active. Waiting for jobs...");

    struct timespec last_heartbeat;

    if (clock_gettime(CLOCK_MONOTONIC, &last_heartbeat) < 0) {
        return -1;
    }

    if (worker_send_heartbeat(conn, jobs) < 0) {
        return -1;
    }

    if (worker_init_drain() < 0) {
        perror("sigaction");
        return -1;
    }

    while (1) {

        int ready = poll(pfds, 2, OUTPUT_POLL_MS);

        if (ready < 0) {

            if (errno == EINTR)
                continue;

            perror("poll");
            return -1;
        }

        if (pfds[1].revents & POLLIN) {
            int result = worker_read_drain_command();

            if (result != 0) {
                pfds[1].fd = -1;
            }
        }

        if (pfds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            pfds[1].fd = -1;
        }

        if (worker_drain_requested() && !conn->draining) {
            if (worker_begin_drain(conn) < 0)
                return -1;
        }

        if (ready > 0) {

            if (pfds[0].revents & POLLIN) {

                uint32_t type;
                uint32_t len;
                void *payload = NULL;

                if (recv_msg(conn->fd, &type, &payload, &len) < 0) {
                    log_line(tag, "Scheduler connection lost.");
                    return WORKER_LOOP_DISCONNECTED;
                }

                switch (type) {

                    case MSG_JOB_ASSIGN:

                        if (worker_handle_assignment(conn, jobs, payload, len) < 0) {
                            log_line(tag, "Job assignment failed.");
                        }
                        break;
                    
                    case MSG_KILL_JOB:
                        if (len == sizeof(p_kill_job_t)) {
                            p_kill_job_t k;
                            memcpy(&k, payload, sizeof(k));

                            log_line(tag, "Job %d kill requested (%s), sending SIGKILL",
                                k.job_id,
                                k.reason == KILL_PREEMPT ? "preemption" : "cancel");
                        }

                        if (worker_handle_kill(jobs, payload, len) < 0) {
                            log_line(tag, "Failed to handle kill request.");
                        }
                        break;

                    case MSG_BINARY_DATA:
                    case MSG_BINARY_CACHED:
                        if (worker_handle_binary(conn, jobs, type, payload, len) < 0) {
                            free(payload);
                            return WORKER_LOOP_DISCONNECTED;
                        }
                        break;

                    case MSG_CHECKPOINT_DATA:
                        if (worker_handle_checkpoint(conn, jobs, payload, len) < 0) {
                            free(payload);
                            return WORKER_LOOP_DISCONNECTED;
                        }
                        break;

                    case MSG_MIGRATE_JOB: {
                        p_job_ref_t ref;
                        if (len != sizeof(ref)) {
                            log_line(tag, "Malformed migration request.");
                            break;
                        }

                        memcpy(&ref, payload, sizeof(ref));

                        log_line(tag, "Job %d migration requested: SIGTERM, SIGKILL in %ds",
                            ref.job_id, MIGRATE_GRACE_S);
                            
                        worker_job_process_t *p = worker_jobs_find(jobs, ref.job_id);

                        if (!p || p->pid <= 0) {
                            log_line(tag, "Job %d has no running process.", ref.job_id);
                        } else if (worker_begin_migration(p) < 0) {
                            log_line(tag, "Migration of Job %d failed: %s", ref.job_id, strerror(errno));
                        }
                        break;
                    }

                    default:
                        log_line(tag, "Unhandled message type %u", type);
                        break;
                    }

                free(payload);
            }

            if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                log_line(tag, "Scheduler disconnected.");
                return -1;
            }
        }

        if (worker_check_jobs(conn, jobs) < 0) {
            int cause = errno;
            log_line(tag, "Job monitoring failed: %s", strerror(cause));

            if (cause == EPIPE || cause == ECONNRESET || cause == ENOTCONN || cause == ETIMEDOUT)
                return WORKER_LOOP_DISCONNECTED;

            return WORKER_LOOP_ERROR;
        }

        struct timespec now;

        if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) {
            return -1;
        }

        double elapsed = (now.tv_sec - last_heartbeat.tv_sec) + (now.tv_nsec - last_heartbeat.tv_nsec) / 1e9;

        if (elapsed >= HEARTBEAT_INTERVAL_S) {

            if (worker_send_heartbeat(conn, jobs) < 0) {
                log_line(tag, "Failed to send heartbeat.");
                return -1;
            }

            last_heartbeat = now;
        }

        if (conn->draining && jobs->count == 0) {
            log_line(tag, "Drain complete (0 active jobs). "
                "Exiting gracefully.");

            return 0;
        }
    }
}

int main(int argc, char **argv) {
    worker_config_t config;

    if (!parse_args(argc, argv, &config)) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    warn_if_not_running_as_root();
        
    long available_cores = get_available_cores();

    if (available_cores <= 0) {
        fprintf(stderr, "[WORKER] Failed to detect CPU cores.\n");
        return EXIT_FAILURE;
    }

    if (config.cores > (unsigned long)available_cores) {
        fprintf(stderr,
            "[WORKER] Warning: Clamping cores from %u to %ld.\n",
            config.cores,
            available_cores
        );

        config.cores = (unsigned int)available_cores;
    }

    uint64_t available_ram = get_available_ram_mb();

    if (available_ram == 0) {
        fprintf(stderr, "[WORKER] Failed to detect physical RAM.\n");
        return EXIT_FAILURE;
    }

    if (config.ram_mb > available_ram) {
        fprintf(stderr,
            "[WORKER] Warning: Clamping RAM from %" PRIu64
            " MB to %" PRIu64 " MB.\n",
            config.ram_mb,
            available_ram
        );

        config.ram_mb = available_ram;
    }

    printf("[WORKER] Configuration:\n");
    printf("[WORKER] Cores: %u\n", config.cores);
    printf("[WORKER] RAM: %" PRIu64 " MB\n", config.ram_mb);
    printf("[WORKER] GPU: %u\n", config.gpu);
    printf("[WORKER] Discovery port: %u\n", config.discovery_port);

    if (config.scheduler_ip != NULL) {
        printf("[WORKER] Fallback scheduler: %s:%u\n", config.scheduler_ip, config.scheduler_port);
    }
    
    worker_cache_t cache;

    if (cache_init(&cache) < 0) {
        perror("cache_init");
        return EXIT_FAILURE;
    }

    if (cache_scan(&cache) < 0) {
        perror("cache_scan");
        return EXIT_FAILURE;
    }

    worker_connection_t conn;

    if (worker_connect(&config, &conn) < 0) {
        return EXIT_FAILURE;
    }

    if (worker_register(&config, &conn) < 0) {
        worker_disconnect(&conn);
        return EXIT_FAILURE;
    }

    if (cache_send_inventory(&conn, &cache) < 0) {
        worker_disconnect(&conn);
        return EXIT_FAILURE;
    }

    worker_job_table_t jobs;
    worker_jobs_init(&jobs);

    jobs.cache = &cache;

    for (;;) {
        int result = worker_event_loop(&conn, &jobs);
        worker_disconnect(&conn);

        if (result == WORKER_LOOP_DRAINED)
            return EXIT_SUCCESS;

        if (worker_cleanup_all_jobs(&jobs) < 0) {
            log_line("WORKER", "Could not fully clean up the old session.");
            return EXIT_FAILURE;
        }

        if (result != WORKER_LOOP_DISCONNECTED)
            return EXIT_FAILURE;

        if (conn.draining || worker_drain_requested())
            return EXIT_SUCCESS;

        if (worker_reconnect(&config, &conn) < 0)
            return worker_drain_requested() ? EXIT_SUCCESS : EXIT_FAILURE;

        if (cache_send_inventory(&conn, &cache) < 0) {
            log_line("WORKER", "Could not synchronize cache after registration.");
            worker_disconnect(&conn);
            return EXIT_FAILURE;
        }
    }
}
