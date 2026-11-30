/*
 * common/proto.h
 *
 * Wire protocol shared by scheduler, worker and client.
 * ALL message types for all milestones are defined here up front.
 *
 * Framing:  [msg_hdr_t][payload of hdr.len bytes]
 *   - Header fields are in network byte order on the wire; net.c's
 *     send_msg()/recv_msg() convert them. Nobody else touches framing.
 *   - Payload = one fixed struct below, optionally followed by variable
 *     bytes (text, file data, checkpoint data). Variable text is NOT
 *     NUL-terminated on the wire; use hdr.len to find its end.
 *   - Payload structs use fixed-width fields and are sent as-is
 *     (all target machines are little-endian LP64: x86-64, Apple Silicon).
 */
#ifndef OSN_PROTO_H
#define OSN_PROTO_H

#include <stdint.h>
#include "types.h"

/* ------------------------------------------------------------------ */
/* UDP discovery (Sec 2C)                                              */
/*   request : "OSN_DISCOVER"            (broadcast + 127.0.0.1)       */
/*   reply   : "OSN_SCHEDULER <tcp_port>" (unicast to sender)          */
/*   The scheduler IP is taken from recvfrom()'s source address.       */
/*   3 attempts total, 2 s each, then fall back to command-line addr.  */
/* ------------------------------------------------------------------ */
#define OSN_DISCOVERY_PORT_DEFAULT  9999
#define OSN_DISCOVER_REQ            "OSN_DISCOVER"
#define OSN_DISCOVER_REPLY          "OSN_SCHEDULER"
#define OSN_DISCOVERY_ATTEMPTS      3
#define OSN_DISCOVERY_TIMEOUT_S     2

/* ------------------------------------------------------------------ */
/* Framing                                                             */
/* ------------------------------------------------------------------ */
typedef struct {
    uint32_t type;      /* msg_type_t */
    uint32_t len;       /* payload length in bytes */
} msg_hdr_t;

#define MAX_PAYLOAD  (64u * 1024u * 1024u)  /* reject anything bigger */

/* ------------------------------------------------------------------ */
/* Message types                                                       */
/* ------------------------------------------------------------------ */
typedef enum {
    /* ---- Worker <-> Scheduler (1xx) ---- */
    MSG_REGISTER         = 100, /* W->S  p_register_t                      */
    MSG_REGISTER_ACK     = 101, /* S->W  p_register_ack_t                  */
    MSG_HEARTBEAT        = 102, /* W->S  p_heartbeat_t + njobs*job_telemetry_t */
    MSG_JOB_ASSIGN       = 103, /* S->W  p_job_assign_t                    */
    MSG_BINARY_DATA      = 104, /* S->W  p_binary_t + file bytes           */
    MSG_BINARY_CACHED    = 105, /* S->W  p_binary_ref_t                    */
    MSG_CACHE_MISS       = 106, /* W->S  p_binary_ref_t                    */
    MSG_CACHE_INVENTORY  = 107, /* W->S  p_cache_inventory_t + count*hash  */
    MSG_CHECKPOINT_DATA  = 108, /* both  p_checkpoint_t + bytes            */
    MSG_JOB_OUTPUT       = 109, /* W->S  p_output_t + bytes                */
    MSG_JOB_DONE         = 110, /* W->S  p_job_done_t                      */
    MSG_KILL_JOB         = 111, /* S->W  p_kill_job_t (cancel / preempt)   */
    MSG_MIGRATE_JOB      = 112, /* S->W  p_job_ref_t (SIGTERM, SIGKILL +2s)*/
    MSG_DRAIN            = 113, /* W->S  no payload                        */

    /* ---- Client <-> Scheduler (2xx) ---- */
    MSG_LOGIN            = 200, /* C->S  p_login_t (always first message)  */
    MSG_LOGIN_ACK        = 201, /* S->C  p_result_t                        */
    MSG_SUBMIT           = 202, /* C->S  p_submit_t                        */
    MSG_SUBMIT_RESP      = 203, /* S->C  p_submit_resp_t + optional text   */
    MSG_NODES            = 204, /* C->S  no payload                        */
    MSG_STATUS           = 205, /* C->S  p_job_ref_t                       */
    MSG_LOGS             = 206, /* C->S  p_job_ref_t (one-shot)            */
    MSG_LOGS_FOLLOW      = 207, /* C->S  p_job_ref_t (-f)                  */
    MSG_LOGS_UNFOLLOW    = 208, /* C->S  p_job_ref_t (Ctrl+C in -f)        */
    MSG_LOG_CHUNK        = 209, /* S->C  p_output_t + bytes                */
    MSG_LOG_END          = 210, /* S->C  p_job_ref_t + optional p_result_t on follow error */
    MSG_CANCEL           = 211, /* C->S  p_job_ref_t                       */
    MSG_MIGRATE          = 212, /* C->S  p_job_ref_t                       */
    MSG_CRONS            = 213, /* C->S  no payload                        */
    MSG_CANCEL_CRON      = 214, /* C->S  p_cron_ref_t                      */
    MSG_REPLY            = 215, /* S->C  p_result_t + text to print
                                   (answers NODES, STATUS, LOGS, CANCEL,
                                    MIGRATE, CRONS, CANCEL_CRON)           */
    MSG_EVENT            = 216, /* S->C  text only: "[Event] ..." line     */
    MSG_ERROR            = 217  /* any   p_result_t + text                 */
} msg_type_t;

/* Result codes used in replies */
typedef enum {
    RES_OK = 0,
    RES_QUEUE_FULL,     /* Sec 4A */
    RES_BAD_ARGS,
    RES_BAD_DEP,        /* unknown job/group in -depends-on (Sec 8) */
    RES_NOT_FOUND,      /* unknown job id / cron id                 */
    RES_BAD_STATE,      /* e.g. migrate on a non-RUNNING job        */
    RES_ERROR
} result_t;

/* ------------------------------------------------------------------ */
/* Payloads: Worker <-> Scheduler                                      */
/* ------------------------------------------------------------------ */
typedef struct {
    int32_t cores;                      /* already clamped by worker */
    int32_t ram_mb;
    int32_t gpu;
    char    hostname[MAX_HOSTNAME];
} p_register_t;

typedef struct {
    int32_t worker_id;
} p_register_ack_t;

typedef struct {
    int32_t cpu_load_pct;               /* 0..100 (Sec 4D)            */
    int32_t njobs;                      /* telemetry entries that follow */
    int32_t draining;                   /* 0/1                        */
    int32_t _pad;
} p_heartbeat_t;                        /* + njobs * job_telemetry_t  */

typedef enum {
    BIN_BY_NAME  = 0,   /* PATH command: nothing follows, exec by name    */
    BIN_FOLLOWS  = 1    /* MSG_BINARY_DATA or MSG_BINARY_CACHED follows   */
} binary_mode_t;

/*
 * Assignment sequence (matches "After a worker is chosen"):
 *   MSG_JOB_ASSIGN
 *   MSG_CHECKPOINT_DATA                      if has_checkpoint
 *   MSG_BINARY_DATA or MSG_BINARY_CACHED     if binary_mode == BIN_FOLLOWS
 * The worker forks only after every expected piece has arrived.
 * If it gets BINARY_CACHED but the file is gone, it sends MSG_CACHE_MISS
 * and the scheduler answers with MSG_BINARY_DATA (no attempt is used).
 */
typedef struct {
    int32_t    job_id;
    int32_t    attempt;
    job_spec_t spec;
    char       hash[HASH_HEX_LEN];      /* "" for BIN_BY_NAME          */
    uint8_t    binary_mode;             /* binary_mode_t               */
    uint8_t    has_checkpoint;          /* 0/1                         */
    uint8_t    _pad[2];
} p_job_assign_t;

typedef struct {
    int32_t  job_id;
    uint32_t size;                      /* bytes of file that follow   */
    char     hash[HASH_HEX_LEN];
    char     name[MAX_PATH_LEN];        /* base file name for cache/   */
} p_binary_t;                           /* + size bytes                */

typedef struct {
    int32_t job_id;
    char    hash[HASH_HEX_LEN];
} p_binary_ref_t;                       /* BINARY_CACHED, CACHE_MISS   */

typedef struct {
    int32_t count;
} p_cache_inventory_t;                  /* + count * char[HASH_HEX_LEN] */

typedef struct {
    int32_t  job_id;
    uint32_t seq;                       /* checkpoint number           */
    uint32_t size;                      /* <= CHECKPOINT_MAX           */
} p_checkpoint_t;                       /* + size bytes                */

typedef struct {
    int32_t job_id;
} p_output_t;                           /* + output bytes              */

/*
 * The worker reports facts; the scheduler decides the new state:
 *   kill_reason PREEMPT / MIGRATE -> QUEUED (no attempt used)
 *   kill_reason CANCEL            -> CANCELLED
 *   exited_normally && exit 0     -> COMPLETED
 *   anything else                 -> FAILED, with diagnosis
 */
typedef struct {
    int32_t job_id;
    int32_t exited_normally;            /* WIFEXITED                   */
    int32_t exit_code;                  /* WEXITSTATUS                 */
    int32_t term_signal;                /* WTERMSIG, 0 if none         */
    int32_t kill_reason;                /* kill_reason_t               */
    int32_t _pad;
    int64_t peak_rss_kb;                /* for status of finished job  */
    int64_t cpu_time_ms;
    char    diagnosis[MAX_DIAG_LEN];    /* human-readable (Sec 5E)     */
} p_job_done_t;

typedef struct {
    int32_t job_id;
    int32_t reason;                     /* KILL_CANCEL or KILL_PREEMPT */
} p_kill_job_t;

/* ------------------------------------------------------------------ */
/* Payloads: Client <-> Scheduler                                      */
/* ------------------------------------------------------------------ */
typedef struct {
    char username[MAX_USERNAME];
} p_login_t;

typedef struct {
    job_spec_t spec;
} p_submit_t;

typedef struct {
    int32_t result;                     /* result_t                    */
    int32_t job_id;                     /* 0 if cron or error          */
    int32_t cron_id;                    /* 0 if normal job             */
    int32_t initial_state;              /* job_state_t (QUEUED/WAITING)*/
} p_submit_resp_t;                      /* + optional text, e.g. error */

typedef struct {
    int32_t job_id;
} p_job_ref_t;

typedef struct {
    int32_t cron_id;
} p_cron_ref_t;

typedef struct {
    int32_t result;                     /* result_t                    */
} p_result_t;                           /* + text to print             */

#endif /* OSN_PROTO_H */