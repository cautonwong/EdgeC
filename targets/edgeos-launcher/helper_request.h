#ifndef EDGEOS_LAUNCHER_HELPER_REQUEST_H
#define EDGEOS_LAUNCHER_HELPER_REQUEST_H

/*
 * #652: wire contract between the unprivileged edgeos-launcher and the tiny
 * privileged edgeos-launcher-helper. One SOCK_SEQPACKET datagram carries a
 * fixed helper_request_t header/body followed by a bounded NUL-separated tail
 * (argv/env/egress strings for SPAWN). Every field is validated: no arbitrary
 * path or command, uid/gid must be in the dedicated app pool, app_id is a
 * single path component, and ops are a fixed whitelist.
 */

#include <stddef.h>
#include <stdint.h>

#include "edge_launcher_port.h"

#define HELPER_MAGIC 0x484C5052u      /* request/response header */
#define HELPER_EVENT_MAGIC 0x484C4556u /* asynchronous EXIT event */
#define HELPER_VERSION 1u

#define HELPER_APP_ID_MAX 64
#define HELPER_UID_MIN 20000u
#define HELPER_UID_MAX 29999u
#define HELPER_PATH_MAX 128
#define HELPER_ARG_MAX 64
#define HELPER_ARG_BYTES_MAX 4096
#define HELPER_EGRESS_MAX 32
#define HELPER_FD_MAX 16
#define HELPER_WIRE_MAX 65536
#define HELPER_MAX_APPS 32

enum helper_op {
    HELPER_OP_NONE = 0,
    HELPER_OP_PING = 1,
    HELPER_OP_PREPARE_DATA_DIR = 2,
    HELPER_OP_QUERY_USAGE = 3,
    HELPER_OP_SPAWN = 4,
    HELPER_OP_TERMINATE = 5,
    HELPER_OP_KILL = 6,
};

enum helper_flags {
    HELPER_FLAG_RO_ROOT = 1u << 0,
    HELPER_FLAG_SECCOMP_MINIMAL = 1u << 1,
    HELPER_FLAG_SECCOMP_NATIVE = 1u << 2,
};
#define HELPER_FLAGS_ALLOWED (HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_MINIMAL | HELPER_FLAG_SECCOMP_NATIVE)

enum helper_target_kind {
    HELPER_TARGET_NONE = 0,
    HELPER_TARGET_APP_HOST = 1,
    HELPER_TARGET_NATIVE_MEMFD = 2,
    HELPER_TARGET_SIDECAR_PAYLOAD = 3,
    HELPER_TARGET_APP_HOST_SCRIPT = 4, /* app-host target + sealed script fd */
};

/* Fixed header + body of one helper request. Wire-stable POD: no pointers. */
typedef struct {
    uint32_t magic;      /* HELPER_MAGIC */
    uint32_t version;    /* HELPER_VERSION */
    uint32_t op;         /* enum helper_op */
    uint32_t flags;      /* subset of HELPER_FLAGS_ALLOWED */
    uint32_t request_id; /* echoed in responses */
    uint32_t error_code; /* response only; 0 in requests */
    uint32_t target_kind;/* enum helper_target_kind (SPAWN only) */
    uint32_t payload_len;/* tail bytes following this struct */
    uint32_t uid;
    uint32_t gid;
    uint32_t argv_count;
    uint32_t env_count;
    uint32_t egress_count;
    uint32_t fd_count;
    uint32_t exclude_fd; /* SPAWN: child fd excluded from EDGEC_DEVICE_FDS; 0 = none */
    uint32_t reserved;
    uint32_t reserved2;
    char app_id[HELPER_APP_ID_MAX];
    char data_dir[HELPER_PATH_MAX];
    uint8_t sha256[32];
    launch_spec_t spec; /* full launch spec for SPAWN */
} helper_request_t;

/* Fixed response header. error_code is 0 on success or a negative
 * edge_launch_error_t. */
typedef struct {
    uint32_t magic; /* HELPER_MAGIC */
    uint32_t version;
    uint32_t op;
    uint32_t request_id;
    int32_t error_code;
    uint32_t reserved;
    int32_t pid;
    uint32_t degraded;
    uint64_t usage_bytes;
    int32_t exit_status;
    int32_t term_signal;
    uint32_t reserved2;
} helper_response_t;

/* Unsolicited EXIT event pushed after an app has been reaped. */
typedef struct {
    uint32_t magic; /* HELPER_EVENT_MAGIC */
    uint32_t version;
    uint32_t op; /* HELPER_OP_NONE */
    uint32_t reserved;
    int32_t pid;
    int32_t exit_status; /* WEXITSTATUS or -1 when killed by signal */
    int32_t term_signal; /* WTERMSIG or 0 */
    uint32_t reserved2;
} helper_event_t;

typedef struct {
    const char *argv[HELPER_ARG_MAX];
    const char *env[HELPER_ARG_MAX];
    const char *egress[HELPER_EGRESS_MAX];
} helper_tail_strings_t;

/* 0 ok, negative errno-style code on reject. */
int helper_request_validate(const helper_request_t *req);

/* Parse and validate the bounded NUL-separated tail against req counts.
 * Returned pointers alias tail. 0 ok, negative errno-style code on reject. */
int helper_tail_parse(const helper_request_t *req, const uint8_t *tail, size_t tail_len,
                      helper_tail_strings_t *out);

/* Join apps_root + app_id into out; rejects traversal. 0 ok. */
int helper_app_dir(const char *apps_root, const char *app_id, char *out, size_t cap);

/* Absolute, bounded, normalised data_dir text: single-level paths only, no
 * "."/".." components, no trailing or doubled slash. 1 valid, 0 invalid. */
int helper_data_dir_text_valid(const char *path);

/* True when data_dir is exactly <root>/<single component>. Returns 1 and sets
 * *leaf_out into data_dir on match, 0 otherwise. */
int helper_data_dir_match_root(const char *data_dir, const char *root, const char **leaf_out);

/* True when data_dir matches any configured data root. */
int helper_data_dir_under_any(const char *data_dir, const char *const roots[], size_t root_count,
                              const char **leaf_out);

/* True when an egress entry is an exact member of the comma-separated
 * operator allowlist. */
int helper_egress_entry_allowed(const char *entry, const char *operator_allow);

/* True when cgroup_path is empty or exactly edgeos/<app_id>; callers may not
 * choose another app's cgroup or the daemon leaf. */
int helper_cgroup_path_allowed(const char *app_id, const char *cgroup_path);

/* True when data_dir is <root>/<app_id> for one of the configured roots. */
int helper_data_dir_under_root_for_app(const char *data_dir, const char *const roots[],
                                       size_t root_count, const char *app_id);

#endif
