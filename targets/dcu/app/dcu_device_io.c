/**
 * @file dcu_device_io.c
 * @brief DCU product-side device_io policy for granted Host apps.
 *
 * The opener skeleton (allowlist check, granted-scope walk, safe open) lives
 * in targets/common/product_skeleton. The product owns the static non-core
 * allowlist and the core-port predicate. Core-owned
 * Modbus/DLT645/DLT698 RS485 ports are always denied.
 */
#include "dcu_device_io.h"

#include <stdio.h>
#include <string.h>

static const char *const kDefaultAllowlist[] = {"/dev/ttyUSB0", "/dev/ttyUSB1"};
static const dcu_device_io_policy_t kDefaultPolicy = {
    .allowlist = kDefaultAllowlist,
    .allowlist_count = sizeof(kDefaultAllowlist) / sizeof(kDefaultAllowlist[0]),
    .is_core_port = dcu_device_io_is_core_port,
};

const dcu_device_io_policy_t *dcu_device_io_default_policy(void) {
    return &kDefaultPolicy;
}

int dcu_device_io_is_core_port(const char *path) {
    if (!path) return 1;
    unsigned tty = 0;
    if (strncmp(path, "/tmp/rs485_", 11) == 0) return 1;
    if (strcmp(path, "can0") == 0 || strcmp(path, "/dev/can0") == 0) return 1;
    if (edge_device_io_tty_s_index(path, &tty) && tty >= 1u && tty <= 32u) return 1;
    return 0;
}

/* Callers may hand in a policy with only the allowlist set (tests do); bind
 * the product predicate before delegating to the shared opener. */
static dcu_device_io_policy_t effective_policy(const dcu_device_io_policy_t *policy) {
    dcu_device_io_policy_t effective = *policy;
    if (!effective.is_core_port) effective.is_core_port = dcu_device_io_is_core_port;
    return effective;
}

int dcu_device_io_open_path(const dcu_device_io_policy_t *policy, const char *path,
                                 int *out_fd, char *reason, size_t reason_size) {
    if (!policy) {
        if (reason && reason_size) snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    dcu_device_io_policy_t effective = effective_policy(policy);
    return edge_device_io_open_path(&effective, path, out_fd, reason, reason_size);
}

int dcu_device_open_port(void *ctx, const app_host_device_open_request_t *req, int *out_fds,
                              size_t max_fds, char *reason, size_t reason_size) {
    if (!ctx) {
        return edge_device_io_open_port(NULL, dcu_device_io_default_policy(), req, out_fds,
                                        max_fds, reason, reason_size);
    }
    dcu_device_io_policy_t effective =
        effective_policy((const dcu_device_io_policy_t *)ctx);
    return edge_device_io_open_port(&effective, NULL, req, out_fds, max_fds, reason,
                                    reason_size);
}
