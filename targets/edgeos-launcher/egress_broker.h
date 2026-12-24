#ifndef EDGEOS_LAUNCHER_EGRESS_BROKER_H
#define EDGEOS_LAUNCHER_EGRESS_BROKER_H

#include <sys/types.h>

#include "eapp_verify.h"

/**
 * Fork a per-app unprivileged egress broker child bound to control_fd, a
 * SOCK_SEQPACKET end shared with the app. The broker accepts strict
 * "CONNECT <host> <port>" lines, checks both the signed manifest host list and
 * the operator allowlist, connects with a bounded non-blocking timeout, and
 * replies "OK\n" with the connected TCP fd via SCM_RIGHTS (or "ERR denied\n" /
 * "ERR connect_failed\n" / "ERR invalid\n" without closing control_fd).
 * Returns the broker pid on success, or -1 after reaping a failed child.
 * On success the caller must close its copy of control_fd.
 */
pid_t launcher_egress_broker_spawn(const eapp_manifest_info_t *manifest, const char *app_id,
                                   const char *operator_allow, uint32_t uid, uint32_t gid,
                                   int control_fd);

#endif
