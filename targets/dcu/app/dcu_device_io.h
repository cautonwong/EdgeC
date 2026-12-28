#ifndef DCU_DEVICE_IO_H
#define DCU_DEVICE_IO_H

#include <stddef.h>

#include "app_host_runtime.h"
#include "edge_device_io.h"

#define DCU_DEVICE_IO_MAX EDGE_DEVICE_IO_MAX

/** Product static allowlist of non-core device nodes openable by apps.
 * The opener mechanics live in targets/common/product_skeleton; the product
 * owns only the allowlist and the core-port predicate. */
typedef edge_device_io_policy_t dcu_device_io_policy_t;

const dcu_device_io_policy_t *dcu_device_io_default_policy(void);
int dcu_device_io_is_core_port(const char *path);
int dcu_device_io_open_path(const dcu_device_io_policy_t *policy, const char *path,
                                 int *out_fd, char *reason, size_t reason_size);
int dcu_device_open_port(void *ctx, const app_host_device_open_request_t *req, int *out_fds,
                              size_t max_fds, char *reason, size_t reason_size);

#endif /* DCU_DEVICE_IO_H */
