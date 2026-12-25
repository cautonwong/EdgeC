#ifndef EDGEOS_LAUNCHER_SANDBOX_H
#define EDGEOS_LAUNCHER_SANDBOX_H

#include <linux/filter.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "edge_launcher_port.h"

/** Child-to-daemon pipe record: one fixed-size message per spawn. */
typedef struct {
    int32_t error;
    uint32_t degraded;
} launcher_child_result_t;

/** mkdir -p for the socket dir and cgroup leaf paths. */
int launcher_mkdir_p(const char *path);

/**
 * Under systemd Delegate=yes, move the launcher into <cgroup_root>/daemon and
 * enable +memory +pids +cpu top-down on <cgroup_root> and <cgroup_root>/edgeos.
 * Returns 0 when the root is not a real cgroupfs or delegation succeeded.
 */
int launcher_cgroup_delegate(const char *cgroup_root);

/** Resolve and validate <apps_root>/<app_id>/app-host (root owned, no suid). */
int launcher_resolve_target(const char *apps_root, const launch_spec_t *spec, char *out,
                            size_t out_size, int *out_fd);

/**
 * Map received fds to 3..3+fd_count-1. Sources that already sit inside the
 * destination range are relocated above it first so one dup2 cannot clobber
 * another source fd.
 */
int launcher_map_inherited_fds(const int received[], uint32_t fd_count);

/**
 * Child side after fork: map inherited fds, apply cgroup/mount/uid/seccomp,
 * then fexecve(). egress_proxy_fd is the mapped proxy fd (or -1).
 * native_no_exec installs the native no-exec filter and passes its
 * SECCOMP_RET_USER_NOTIF listener fd to the parent on result_fd. Returns only
 * on failure; *degraded carries applied-bit gaps.
 */
int launcher_child_sandbox(const launch_spec_t *spec, const char *cgroup_root, int target_fd,
                           const char *argv0, const char *args[], const char *env[],
                           const int received[], int keep_fd, int result_fd, int egress_proxy_fd,
                           int native_no_exec, uint32_t *degraded);

/**
 * Fork a per-app unprivileged SECCOMP_RET_USER_NOTIF listener child for
 * notify_fd. The child drops to uid/gid, sets PR_SET_NO_NEW_PRIVS and
 * PR_SET_PDEATHSIG(SIGKILL), closes unrelated fds, and answers every post-exec
 * notification with -EPERM while rate-limiting audit logs. Returns the child
 * pid on success, or -1 after reaping a failed child. The caller must close
 * notify_fd after this returns, success or failure.
 */
pid_t launcher_seccomp_listener_spawn(int notify_fd, const char *app_id, uint32_t uid,
                                      uint32_t gid);

/** Built-in seccomp filters for layout assertions in tests. */
const struct sock_filter *launcher_seccomp_minimal_filter(size_t *len);
const struct sock_filter *launcher_seccomp_native_filter(size_t *len);

#endif
