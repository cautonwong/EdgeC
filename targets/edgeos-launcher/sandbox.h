#ifndef EDGEOS_LAUNCHER_SANDBOX_H
#define EDGEOS_LAUNCHER_SANDBOX_H

#include <linux/filter.h>
#include <stddef.h>
#include <stdint.h>

#include "edge_launcher_port.h"

/** Child-to-daemon pipe record: one fixed-size message per spawn. */
typedef struct {
    int32_t error;
    uint32_t degraded;
} launcher_child_result_t;

/** mkdir -p for the socket dir and cgroup leaf paths. */
int launcher_mkdir_p(const char *path);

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
                           const char *argv0, int target_is_script, const char *args[],
                           const char *env[], const int received[], int keep_fd, int result_fd,
                           int egress_proxy_fd, int native_no_exec, uint32_t *degraded);

/** Built-in seccomp filters for layout assertions in tests. */
const struct sock_filter *launcher_seccomp_minimal_filter(size_t *len);
const struct sock_filter *launcher_seccomp_native_filter(size_t *len);

#endif
