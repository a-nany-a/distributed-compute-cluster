/*
 * common/types.h
 *
 * Shared types for scheduler, worker and client.
 * Contains the FULL lifecycle (all milestones) so nobody has to add
 * fields later on three branches at once.
 *
 * Rule: after this is merged to main, changes go through one owner
 * as small separate PRs.
 */
#ifndef OSN_TYPES_H
#define OSN_TYPES_H

#include <stdint.h>
#include <stdbool.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* Limits                                                              */
/* ------------------------------------------------------------------ */
#define MAX_USERNAME          32          /* 1..31 chars + NUL (Sec 3)        */
#define MAX_PATH_LEN          256
#define MAX_HOSTNAME          64
#define MAX_DEPS              64          /* resolved dependency ids (Sec 8)  */
#define MAX_DEPS_STR          256         /* raw "-depends-on 1,2,g3" text    */
#define HASH_HEX_LEN          65          /* SHA-256 hex + NUL; SHA-1 fits    */
#define MAX_JOBS_PER_WORKER   64
#define MAX_CACHED_HASHES     256         /* per worker, scheduler's view     */
#define MAX_DIAG_LEN          256         /* crash diagnosis text (Sec 5E)    */
#define CHECKPOINT_MAX        (16 * 1024) /* "a few KB" (Sec 14)              */
#define OUTPUT_KEEP_BYTES     (64 * 1024) /* per-job log kept in memory (6)   */

/* ------------------------------------------------------------------ */
/* Tunables (constants, not command-line flags)                        */
/* ------------------------------------------------------------------ */
#define QUEUE_CAPACITY        1024        /* Sec 4A */
#define MAX_ATTEMPTS          3           /* Sec 4C */
#define HEARTBEAT_INTERVAL_S  2           /* Sec 4C */
#define SUSPECT_AFTER_MISSES  1           /* Sec 4C */
#define DEAD_AFTER_MISSES     3           /* Sec 4C */
#define AGING_INTERVAL_S      10          /* Sec 4B */
#define MIGRATE_GRACE_S       2           /* SIGTERM -> SIGKILL (Sec 14) */
#define OUTPUT_POLL_MS        500         /* Sec 5B */
#define CHECKPOINT_POLL_MS    500         /* Sec 14 */
#define DEFAULT_CACHE_MB      512         /* Sec 13 */
#define JOB_NPROC_LIMIT       64          /* RLIMIT_NPROC (Sec 5A) */
#define FIRST_WORKER_ID       1001
#define QUOTA_PERCENT         50          /* Sec 11: strictly more than this */

/* ------------------------------------------------------------------ */
/* Enums                                                               */
/* ------------------------------------------------------------------ */
typedef enum {
    JOB_WAITING = 0,        /* blocked on deps (Sec 8)                 */
    JOB_QUEUED,
    JOB_RUNNING,
    JOB_COMPLETED,          /* exit code 0                             */
    JOB_FAILED,             /* non-zero exit, signal, timeout, ...     */
    JOB_CANCELLED,          /* user cancel or failed dependency        */
    JOB_LOST,               /* transient: worker went DEAD (Sec 4C)    */
    JOB_FAILED_PERMANENT    /* ran out of attempts (Sec 4C)            */
} job_state_t;

typedef enum {
    WORKER_ALIVE = 0,
    WORKER_SUSPECTED,
    WORKER_DEAD,
    WORKER_DRAINING
} worker_state_t;

/* Named ALGO_* because SCHED_FIFO already exists in <sched.h> on Linux. */
typedef enum {
    ALGO_FIFO = 0,
    ALGO_PRIORITY
} sched_algo_t;

/* Why the worker killed a job itself (Sec 5E: report reason, not signal). */
typedef enum {
    KILL_NONE = 0,          /* job ended on its own                    */
    KILL_TIMEOUT,           /* wall-clock or RLIMIT_CPU (Sec 5A)       */
    KILL_MEMORY,            /* macOS RSS watchdog (Sec 5A)             */
    KILL_CANCEL,            /* Sec 5C                                  */
    KILL_PREEMPT,           /* Sec 10 -> back to QUEUED, no attempt    */
    KILL_MIGRATE,           /* Sec 14 -> back to QUEUED, no attempt    */
    KILL_DISCONNECT         /* worker lost scheduler connection        */
} kill_reason_t;

static inline const char *job_state_str(job_state_t s) {
    switch (s) {
    case JOB_WAITING:          return "WAITING";
    case JOB_QUEUED:           return "QUEUED";
    case JOB_RUNNING:          return "RUNNING";
    case JOB_COMPLETED:        return "COMPLETED";
    case JOB_FAILED:           return "FAILED";
    case JOB_CANCELLED:        return "CANCELLED";
    case JOB_LOST:             return "LOST";
    case JOB_FAILED_PERMANENT: return "FAILED_PERMANENT";
    }
    return "UNKNOWN";
}

static inline const char *worker_state_str(worker_state_t s) {
    switch (s) {
    case WORKER_ALIVE:     return "ALIVE";
    case WORKER_SUSPECTED: return "SUSPECTED";
    case WORKER_DEAD:      return "DEAD";
    case WORKER_DRAINING:  return "DRAINING";
    }
    return "UNKNOWN";
}

static inline bool job_state_is_terminal(job_state_t s) {
    return s == JOB_COMPLETED || s == JOB_FAILED ||
           s == JOB_CANCELLED || s == JOB_FAILED_PERMANENT;
}

/* ------------------------------------------------------------------ */
/* Wire-safe structs (fixed-width fields, no pointers).                */
/* Also used inside proto.h payloads.                                  */
/* ------------------------------------------------------------------ */

/* What a user asks for with `submit` (Sec 3, 8, 10, 12). */
typedef struct {
    char    binary[MAX_PATH_LEN];      /* path, or bare command in PATH  */
    int32_t cores;                     /* required                       */
    int32_t ram_mb;                    /* required                       */
    int32_t time_sec;                  /* required                       */
    int32_t prio;                      /* required, 1 (high) .. 3 (low)  */
    int32_t gpu;                       /* default 0                      */
    int32_t preemptible;               /* 0/1  (Sec 10)                  */
    int32_t group;                     /* 0 = no group (Sec 8)           */
    int32_t every_sec;                 /* 0 = not a cron (Sec 12)        */
    char    depends_on[MAX_DEPS_STR];  /* raw text, scheduler resolves   */
} job_spec_t;

/* Live numbers for one running job (Sec 5D), sent in heartbeats. */
typedef struct {
    int32_t job_id;
    int32_t _pad;                      /* keeps int64s 8-byte aligned    */
    int64_t rss_kb;
    int64_t peak_rss_kb;
    int64_t page_faults;
    int64_t cpu_time_ms;
} job_telemetry_t;

/* ------------------------------------------------------------------ */
/* Scheduler-side records (in memory only, never sent raw).            */
/* ------------------------------------------------------------------ */

typedef struct job {
    int32_t         id;
    char            user[MAX_USERNAME];
    int             owner_conn;        /* submitting client's connection,
                                          -1 if it disconnected          */
    job_spec_t      spec;
    job_state_t     state;

    /* Ordering and aging (Sec 4B) */
    uint64_t        submit_seq;        /* global submission counter       */
    time_t          submit_time;
    time_t          queued_since;      /* reset each time it re-enters QUEUED */
    int             eff_prio;          /* recomputed every pass           */

    /* Placement */
    int32_t         worker_id;         /* -1 when not placed              */
    time_t          start_time;
    int             attempt;           /* starts at 1; +1 only when its
                                          worker dies (Sec 4C)            */

    /* Dependencies (Sec 8) */
    int32_t         deps[MAX_DEPS];    /* resolved at submit, groups expanded */
    int             ndeps;

    /* Preemption (Sec 10) */
    int32_t         preempt_hold_for;  /* prio-1 job we yield to, 0 = none */

    /* Migration (Sec 14) */
    int32_t         migrated_from;     /* worker to avoid, 0 = none       */
    bool            migrating;         /* SIGTERM sent, waiting for exit  */

    /* Checkpoint (Sec 14) */
    uint8_t        *ckpt_data;         /* malloc'd, NULL if none          */
    uint32_t        ckpt_len;
    uint32_t        ckpt_seq;          /* "checkpoint #N"                 */
    time_t          ckpt_time;

    /* Executable caching (Sec 13) */
    char            binary_hash[HASH_HEX_LEN]; /* "" for PATH commands    */
    bool            binary_is_file;    /* false -> run by name, no transfer */

    /* Cron (Sec 12) */
    int32_t         cron_id;           /* 0 = not spawned by a cron       */
    int32_t         cron_run;          /* run #N                          */

    /* Telemetry and result (Sec 5D, 5E) */
    job_telemetry_t telem;
    int32_t         exit_code;
    int32_t         term_signal;
    kill_reason_t   kill_reason;
    char            diagnosis[MAX_DIAG_LEN];
    time_t          end_time;
} job_t;

typedef struct worker {
    int32_t         id;
    int             conn;              /* connection id / fd              */
    worker_state_t  state;
    char            addr[64];
    char            hostname[MAX_HOSTNAME];

    int32_t         total_cores, free_cores;
    int32_t         total_ram_mb, free_ram_mb;
    int32_t         total_gpu, free_gpu;

    int32_t         cpu_load_pct;      /* from heartbeat (Sec 4D)         */
    int32_t         running_jobs[MAX_JOBS_PER_WORKER];
    int             nrunning;

    time_t          last_heartbeat;    /* Sec 4C */
    int             missed_heartbeats;

    char            cached[MAX_CACHED_HASHES][HASH_HEX_LEN]; /* Sec 13 */
    int             ncached;
} worker_t;

typedef struct cron_template {
    int32_t         id;                /* own numbering, starts at 1      */
    char            user[MAX_USERNAME];
    int             owner_conn;
    job_spec_t      spec;              /* every_sec > 0                   */
    time_t          next_due;
    int32_t         runs;
    bool            active;            /* false after cancel-cron         */
} cron_template_t;

#endif /* OSN_TYPES_H */
