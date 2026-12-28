/**
 * @file edge_device_io.h
 * @brief Shared device_io opener skeleton for granted Host apps.
 *
 * Anti-drift rule for targets/common (Stage 2, #645): common holds only the
 * isomorphic product skeleton (startup / assembly / lifecycle / port
 * mechanics) that at least two products already carry. Business logic stays
 * in domain/, components/ or the product target; a helper is lifted here only
 * on its second encounter, never speculatively for a future product.
 *
 * The product owns the static non-core allowlist and the core-port predicate;
 * this skeleton opens only the specific granted device_io scopes for the app
 * with O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK after checking the manifest
 * capability and active scopes.
 */
#ifndef EDGE_DEVICE_IO_H
#define EDGE_DEVICE_IO_H

#include <stddef.h>

#include "app_host_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_DEVICE_IO_MAX APP_HOST_DEVICE_IO_MAX

/** Product predicate: nonzero when @p path is a core-owned port, never openable. */
typedef int (*edge_device_io_core_port_fn)(const char *path);

/** Product static allowlist of non-core device nodes openable by apps. */
typedef struct {
    const char *const *allowlist;
    size_t allowlist_count;
    edge_device_io_core_port_fn is_core_port; /**< required; NULL fails closed */
} edge_device_io_policy_t;

/** Parse "/dev/ttyS<n>" (n <= 9999). Returns 1 and sets @p index on match. */
int edge_device_io_tty_s_index(const char *path, unsigned *index);

int edge_device_io_open_path(const edge_device_io_policy_t *policy, const char *path,
                             int *out_fd, char *reason, size_t reason_size);

/** Open every granted device_io scope; @p policy NULL uses @p default_policy. */
int edge_device_io_open_port(const edge_device_io_policy_t *policy,
                             const edge_device_io_policy_t *default_policy,
                             const app_host_device_open_request_t *req, int *out_fds,
                             size_t max_fds, char *reason, size_t reason_size);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_DEVICE_IO_H */
