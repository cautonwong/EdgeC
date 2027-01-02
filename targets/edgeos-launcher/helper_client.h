#ifndef EDGEOS_LAUNCHER_HELPER_CLIENT_H
#define EDGEOS_LAUNCHER_HELPER_CLIENT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "edge_launcher_port.h"
#include "helper_request.h"

/**
 * Connect to the privileged helper and PING it, retrying until timeout_ms.
 * Returns 0 when a connection answered PING, -1 otherwise.
 */
int helper_client_wait_ready(const char *socket_path, int timeout_ms);

/** Open one SOCK_SEQPACKET connection to the helper; -1 on failure. */
int helper_client_connect(const char *socket_path);

/** PING an existing connection. Returns 0 or a negative edge_launch_error_t. */
int helper_client_ping(int fd);

int helper_client_prepare_data_dir(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                                   const char *data_dir, helper_event_t *stash, size_t *stash_count,
                                   size_t stash_cap);
int helper_client_query_usage(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                              const char *data_dir, uint64_t *usage, helper_event_t *stash,
                              size_t *stash_count, size_t stash_cap);
int helper_client_spawn(int fd, const launch_spec_t *spec, uint32_t target_kind,
                        const uint8_t sha256[32], const char *const args[],
                        const char *const env[], const char *const egress[], size_t egress_count,
                        const int inherit_fds[], int target_fd, int exclude_fd, pid_t *pid,
                        uint32_t *degraded, helper_event_t *stash, size_t *stash_count,
                        size_t stash_cap);
int helper_client_terminate(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                            helper_event_t *stash, size_t *stash_count, size_t stash_cap);
int helper_client_kill(int fd, const char *app_id, uint32_t uid, uint32_t gid,
                       helper_event_t *stash, size_t *stash_count, size_t stash_cap);

/**
 * Read one queued datagram on a polled helper connection.
 * Returns 0 with *ev filled, 1 on EOF/close, -1 on protocol error.
 */
int helper_client_recv_event(int fd, helper_event_t *ev);

#endif
