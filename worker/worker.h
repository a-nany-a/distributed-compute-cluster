#ifndef WORKER_H
#define WORKER_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#include <stddef.h>

#include "../common/types.h"
#include "../common/proto.h"

#define DEFAULT_DISCOVERY_PORT 9999

#define WORKER_NPROC_LIMIT 64

struct worker_cache;

typedef struct {
    char *scheduler_ip;
    uint16_t scheduler_port;

    unsigned int cores;
    uint64_t ram_mb;
    unsigned int gpu;

    uint16_t discovery_port;
} worker_config_t;

typedef struct {
    int fd;
    int32_t worker_id;
    bool draining;
    char connected_ip[256];
    uint16_t connected_port;
} worker_connection_t;

typedef struct {
    int32_t job_id;
    pid_t pid;

    struct timespec started_at;
    struct timespec deadline;

    bool timed_out;
    bool finished;

    int wait_status;

    char workdir[64];

    int output_fd;
    off_t output_offset;

    bool workdir_created;

    int32_t ram_limit_mb;
    int32_t time_limit_sec;

    kill_reason_t kill_reason;

    job_telemetry_t telemetry;

    struct timespec checkpoint_mtime;
    bool checkpoint_seen;
    uint32_t checkpoint_seq;

    bool migrating;
    bool migration_kill_sent;
    struct timespec migration_deadline;

    int checkpoint_fd;
    char copied_name[MAX_PATH_LEN];
} worker_job_process_t;

typedef struct {
    bool occupied;
    worker_job_process_t process;

    p_job_assign_t assignment;
    bool waiting_binary;
    bool waiting_checkpoint;

    char pinned_hash[HASH_HEX_LEN];
    uint8_t *restore_data;
    uint32_t restore_len;

    char binary_source[640];
} worker_job_slot_t;

typedef struct {
    worker_job_slot_t slots[MAX_JOBS_PER_WORKER];
    size_t count;

    struct worker_cache *cache;
} worker_job_table_t;

int worker_start_job(
    int32_t job_id, 
    const job_spec_t *spec,                 
    const char *binary_source, 
    worker_job_process_t *process,
    bool has_restore, 
    const uint8_t *restore_data,                 
    uint32_t restore_len
);

int worker_poll_job(worker_job_process_t *process);

int worker_monitor_output(
    worker_connection_t *conn,
    worker_job_process_t *process
);

void worker_close_output(worker_job_process_t *process);

int worker_connect(
    const worker_config_t *config,
    worker_connection_t *conn
);

int worker_register(
    const worker_config_t *config,
    worker_connection_t *conn
);

void worker_disconnect(worker_connection_t *conn);

void worker_jobs_init(worker_job_table_t *table);

worker_job_process_t *worker_jobs_find(
    worker_job_table_t *table,
    int32_t job_id
);

worker_job_process_t *worker_jobs_add(
    worker_job_table_t *table,
    int32_t job_id
);

int worker_jobs_remove(
    worker_job_table_t *table,
    int32_t job_id
);

int worker_handle_assignment(
    worker_connection_t *conn,
    worker_job_table_t *jobs,
    const void *payload,
    uint32_t len
);

int worker_check_jobs(
    worker_connection_t *conn,
    worker_job_table_t *jobs
);

int worker_cleanup_job(
    worker_job_process_t *process
);

int worker_send_heartbeat(
    worker_connection_t *conn,
    worker_job_table_t *jobs
);

int worker_collect_telemetry(
    worker_job_process_t *process
);

int worker_check_memory(
    worker_job_process_t *process
);

void worker_diagnose_job(
    const worker_job_process_t *process,
    char *buffer,
    size_t size
);

int worker_terminate_job(
    worker_job_process_t *process,
    kill_reason_t reason
);

int worker_handle_kill(
    worker_job_table_t *jobs,
    const void *payload,
    uint32_t len
);

int worker_init_drain(void);

bool worker_drain_requested(void);

int worker_read_drain_command(void);

int worker_begin_drain(
    worker_connection_t *conn
);

int worker_cleanup_all_jobs(
    worker_job_table_t *jobs
);

int worker_reconnect(
    const worker_config_t *config,
    worker_connection_t *conn
);

int worker_prepare_checkpoint(
    const char *workdir
);

int worker_poll_checkpoint(
    worker_connection_t *conn,
    worker_job_process_t *process
);

int worker_begin_migration(
    worker_job_process_t *process
);

int worker_check_migration(
    worker_job_process_t *process
);

int worker_handle_binary(
    worker_connection_t *conn, 
    worker_job_table_t *jobs,   
    uint32_t type, 
    const void *payload, 
    uint32_t len
);

int worker_handle_checkpoint(
    worker_connection_t *conn, 
    worker_job_table_t *jobs,               
    const void *payload, 
    uint32_t len
);

#endif
