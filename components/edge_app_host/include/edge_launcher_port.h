#ifndef EDGE_LAUNCHER_PORT_H
#define EDGE_LAUNCHER_PORT_H

/**
 * @file edge_launcher_port.h
 * @brief Client protocol for the edgeos-launcher service (W1-04, #652).
 *
 * The launcher is an unprivileged service (User=edge-launcher) on
 * /run/edgeos/launcher.sock (mode 0660, group edge-launcher). It owns the
 * UDS management plane, SO_PEERCRED allowlist, Ed25519 package verification,
 * manifest/policy checks and quota accounting. Privileged operations are
 * delegated over a separate fixed-struct SOCK_SEQPACKET protocol to the tiny
 * root helper edgeos-launcher-helper (setuid/setgid/mount/chown/cgroup/kill and
 * root-owned payload materialization; see targets/edgeos-launcher/helper_main.c),
 * which accepts only the launcher uid and never parses JSON or signatures.
 *
 * A product connects, is checked against an explicit UID allowlist with
 * SO_PEERCRED, and sends a launch_spec_t plus up to EDGEC_LAUNCH_FD_MAX
 * inherited fds over SCM_RIGHTS. The launcher verifies the installed .eapp
 * signature and forwards the validated spec to the helper, which opens the
 * fixed app-host path (root owned, no setuid), applies cgroup v2 + mount
 * namespace + UID drop + seccomp, and fexecve()s app-host. The connection stays
 * open as the app's lifetime token; closing it makes the launcher terminate the
 * app through the helper.
 *
 * The daemon is configured by flags (systemd unit), not by the client:
 *   --socket <path>       default /run/edgeos/launcher.sock
 *   --peers-file <path>   default /etc/edgeos/launcher-peers.conf
 *   --allowed-uid <uid>   repeatable, merged with the peers file
 *   --pubkey <path>       default /etc/edgeos/launcher-ed25519.pub
 *   --apps-root <path>    default /var/edgeos/apps
 *   --cgroup-root <path>  default /sys/fs/cgroup
 *   --allow-egress H[,H]  exact operator egress host allowlist; manifest
 *                         capabilities.egress.hosts must be a subset.
 *
 * Native apps run the signed package ELF payload after entry_sha256 check.
 * Inherited fds map to fd 3 (ABI transport) and fd 4..15 (device fds, exported
 * in EDGEC_DEVICE_FDS). When the manifest declares allowlisted egress hosts,
 * the launcher adds a host-side egress proxy fd in 4..15 and exports its
 * number in EDGEC_EGRESS_PROXY_FD; apps talk only to the proxy (CONNECT host
 * port), and the launcher enforces the per-app manifest host list at runtime.
 *
 * Point-shm hot path (#627): with EDGEC_LAUNCH_FLAG_POINT_SHM the last three
 * client fds are the point-shm read segment, publish ring and wake eventfd
 * (in that order, after any device fds). The sandbox excludes them from
 * EDGEC_DEVICE_FDS and exports their mapped numbers as
 * EDGEC_POINT_SHM_READ_FD / EDGEC_POINT_SHM_PUBLISH_FD /
 * EDGEC_POINT_SHM_WAKE_FD, exactly like the direct-spawn path, so the C SDK
 * attaches identically under the sandbox. The egress proxy fd, when present,
 * is appended by the daemon after the shm trio. Clients may not set any of
 * these env names themselves (edge_launcher_env_entry_valid denies them);
 * only the sandbox mints them from the fd layout it mapped. A client that
 * cannot fit the trio inside the fd budget simply omits the flag and the
 * app stays on the JSON/UDS path (fail-closed, never a launch failure).
 */

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGEC_LAUNCH_APP_ID_MAX 64u
#define EDGEC_LAUNCH_PATH_MAX 128u
#define EDGEC_LAUNCH_ARG_MAX 64u
#define EDGEC_LAUNCH_FD_MAX 16u
#define EDGEC_LAUNCH_DEVICE_FD_MAX 12u /* fd 4..15; fd 3 is the ABI socket */
#define EDGEC_LAUNCH_ARG_BYTES_MAX 4096u
#define EDGEC_LAUNCH_WIRE_MAX 65536u
#define EDGEC_LAUNCH_FD_BASE 3

#define EDGEC_LAUNCH_UID_MIN 20000u
#define EDGEC_LAUNCH_UID_MAX 29999u

#define EDGEC_LAUNCHER_SOCKET_DEFAULT "/run/edgeos/launcher.sock"
#define EDGEC_LAUNCHER_PEERS_DEFAULT "/etc/edgeos/launcher-peers.conf"
#define EDGEC_LAUNCHER_PUBKEY_DEFAULT "/etc/edgeos/launcher-ed25519.pub"

#define EDGEC_LAUNCH_REPORT_MAGIC 0x454C4E43u
#define EDGEC_LAUNCH_EXIT_MAGIC 0x454C4558u

/** Negative codes; 0 is success. */
typedef enum {
    EDGEC_LAUNCH_OK = 0,
    EDGEC_LAUNCH_ERR_ARG = -1,
    EDGEC_LAUNCH_ERR_APP_ID = -2,
    EDGEC_LAUNCH_ERR_UID = -3,
    EDGEC_LAUNCH_ERR_PATH = -4,
    EDGEC_LAUNCH_ERR_PRIVILEGE = -5,
    EDGEC_LAUNCH_ERR_SYSTEM = -6,
    EDGEC_LAUNCH_ERR_EXEC = -7,
    EDGEC_LAUNCH_ERR_TIMEOUT = -8,
    EDGEC_LAUNCH_ERR_PROTOCOL = -9,
    EDGEC_LAUNCH_ERR_SIGNATURE = -10
} edge_launch_error_t;

/** Bits reported when the target platform cannot honor a hardening step. */
#define EDGEC_LAUNCH_DEGRADED_CGROUP (1u << 0)
#define EDGEC_LAUNCH_DEGRADED_MOUNT (1u << 1)
#define EDGEC_LAUNCH_DEGRADED_SECCOMP (1u << 2)

/** flags bit: production mode refuses to start when a hardening step fails. */
#define EDGEC_LAUNCH_FLAG_REQUIRE_ISOLATION (1u << 0)
/** flags bit: last EDGEC_LAUNCH_POINT_SHM_FD_COUNT client fds are the
 * point-shm read/publish/wake trio (see file header). Requires
 * fd_count >= 1 + EDGEC_LAUNCH_POINT_SHM_FD_COUNT. */
#define EDGEC_LAUNCH_FLAG_POINT_SHM (1u << 1)
#define EDGEC_LAUNCH_FLAG_ALL \
    (EDGEC_LAUNCH_FLAG_REQUIRE_ISOLATION | EDGEC_LAUNCH_FLAG_POINT_SHM)
#define EDGEC_LAUNCH_POINT_SHM_FD_COUNT 3u

typedef enum {
    EDGEC_LAUNCH_SECCOMP_OFF = 0,
    EDGEC_LAUNCH_SECCOMP_MINIMAL = 1
} edge_launch_seccomp_t;

/**
 * Launch request. Wire-stable: the client and service exchange this struct
 * verbatim, so fields keep fixed widths and no pointers are stored here.
 */
typedef struct {
    char app_id[EDGEC_LAUNCH_APP_ID_MAX];
    char cgroup_path[EDGEC_LAUNCH_PATH_MAX]; /**< leaf under cgroup root; empty -> edgeos/<app_id> */
    char data_dir[EDGEC_LAUNCH_PATH_MAX];    /**< empty -> no data bind mount */
    uint32_t uid;
    uint32_t gid;
    uint32_t seccomp_profile; /**< edge_launch_seccomp_t */
    uint32_t argv_count;
    uint32_t env_count;
    uint32_t fd_count;
    uint32_t pids_max;
    uint32_t cpu_ms_per_sec; /**< 0 = no CPU quota */
    uint64_t mem_max_bytes;
    uint32_t flags; /**< EDGEC_LAUNCH_FLAG_* */
    uint32_t reserved;
} launch_spec_t;

/** Spawn acknowledgement; control_fd stays open for the app's lifetime. */
typedef struct {
    pid_t pid; /**< app-host pid; 0 on failure */
    int32_t error_code;
    uint32_t degraded; /**< EDGEC_LAUNCH_DEGRADED_* bits actually applied */
    int control_fd;    /**< -1 on failure; close with edge_launcher_release() */
} launch_result_t;

/** Exit notice the launcher sends on the control fd before closing it. */
typedef struct {
    uint32_t magic; /**< EDGEC_LAUNCH_EXIT_MAGIC */
    int32_t pid;
    int32_t exit_status; /**< WEXITSTATUS, or -1 when the app died by signal */
    int32_t term_signal; /**< WTERMSIG, or 0 */
} launch_exit_t;

/**
 * Spawn app-host through the launcher service.
 * Returns 0 and fills result on success; a negative edge_launch_error_t on
 * failure with result->error_code set. On success the caller owns
 * result->control_fd and must eventually call edge_launcher_release().
 */
int edge_launcher_spawn(const char *socket_path,
                        const launch_spec_t *spec,
                        const char *const args[],
                        const char *const env[],
                        const int inherit_fds[],
                        launch_result_t *result);

/**
 * Wait up to timeout_ms for the app to exit. Returns 0 when an exit notice was
 * consumed, 1 on timeout (still running), negative on protocol/IO error.
 * The control fd is left open; release it with edge_launcher_release().
 */
int edge_launcher_wait(launch_result_t *result, int timeout_ms, launch_exit_t *out);

/** Close the control fd. The launcher terminates the app when this happens. */
void edge_launcher_release(launch_result_t *result);

/** Pure validation of spec fields, shared by client and service. */
int edge_launcher_validate_spec(const launch_spec_t *spec);

/** Reject env entries that would load code into app-host (LD_*, PYTHON*, ...). */
int edge_launcher_env_entry_valid(const char *entry);

/** Derive `<apps_root>/<app_id>/app-host`; fails on a bad app_id or overflow. */
int edge_launcher_derive_app_host(const char *apps_root, const char *app_id,
                                  char *out, size_t out_size);

const char *edge_launcher_strerror(int code);

/**
 * Client operations for the launcher service.  edge_app_host owns this
 * contract (it is the consumer); infra/platform implements it and the
 * composition root binds it, so the component never links infra directly.
 */
typedef struct {
    int (*spawn)(const char *socket_path,
                 const launch_spec_t *spec,
                 const char *const args[],
                 const char *const env[],
                 const int inherit_fds[],
                 launch_result_t *result);
    int (*wait)(launch_result_t *result, int timeout_ms, launch_exit_t *out);
    void (*release)(launch_result_t *result);
} edge_launcher_client_ops_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_LAUNCHER_PORT_H */
