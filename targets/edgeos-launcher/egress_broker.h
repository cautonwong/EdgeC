#ifndef EDGEOS_LAUNCHER_EGRESS_BROKER_H
#define EDGEOS_LAUNCHER_EGRESS_BROKER_H

#include <stdint.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "eapp_verify.h"

/**
 * Return non-zero when a resolved address may be dialed. Loopback is rejected
 * unless allow_loopback is set; link-local, RFC1918, IPv6 ULA, unspecified and
 * IPv4-mapped IPv6 addresses are always classified by their unwrapped IP.
 */
int launcher_egress_addr_allowed(const struct sockaddr *addr, socklen_t len, int allow_loopback);

/**
 * Match a comma-separated host[:port] policy list against an exact host and
 * port. Entries without a port default to 443.
 */
int launcher_egress_policy_allows(const char *allow, const char *host, uint16_t port);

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
                                   int control_fd, int allow_loopback);

#endif
