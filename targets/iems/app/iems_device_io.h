#ifndef IEMS_DEVICE_IO_H
#define IEMS_DEVICE_IO_H

#include <stddef.h>

#include "app_host_runtime.h"

#define IEMS_DEVICE_IO_MAX APP_HOST_DEVICE_IO_MAX

/** Product static allowlist of non-core device nodes openable by apps. */
typedef struct {
    const char *const *allowlist;
    size_t allowlist_count;
} iems_device_io_policy_t;

const iems_device_io_policy_t *iems_device_io_default_policy(void);
int iems_device_io_is_core_port(const char *path);
int iems_device_io_open_path(const iems_device_io_policy_t *policy, const char *path,
                                 int *out_fd, char *reason, size_t reason_size);
int iems_device_open_port(void *ctx, const app_host_device_open_request_t *req, int *out_fds,
                              size_t max_fds, char *reason, size_t reason_size);

#endif /* IEMS_DEVICE_IO_H */
