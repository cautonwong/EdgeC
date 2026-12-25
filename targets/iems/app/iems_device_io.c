/**
 * @file iems_device_io.c
 * @brief IEMS product-side device_io opener for granted Host apps.
 *
 * The product owns the static non-core allowlist and opens only the specific
 * granted device_io scopes for the app with O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK
 * after checking the manifest capability and active scopes. Core-owned Modbus
 * RTU and SCADA serial ports are always denied.
 */
#include "iems_device_io.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const kDefaultAllowlist[] = {"/dev/ttyS3", "/dev/ttyS4"};
static const iems_device_io_policy_t kDefaultPolicy = {
    .allowlist = kDefaultAllowlist,
    .allowlist_count = sizeof(kDefaultAllowlist) / sizeof(kDefaultAllowlist[0]),
};

const iems_device_io_policy_t *iems_device_io_default_policy(void) {
    return &kDefaultPolicy;
}

static int tty_s_index(const char *path, unsigned *index) {
    if (!path || strncmp(path, "/dev/ttyS", 9) != 0) return 0;
    const char *p = path + 9;
    if (!*p) return 0;
    unsigned value = 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        value = value * 10u + (unsigned)(*p - '0');
        if (value > 9999u) return 0;
    }
    if (index) *index = value;
    return 1;
}

int iems_device_io_is_core_port(const char *path) {
    if (!path) return 1;
    unsigned tty = 0;
    if (strncmp(path, "/tmp/rs485_", 11) == 0) return 1;
    if (strcmp(path, "can0") == 0 || strcmp(path, "/dev/can0") == 0) return 1;
    if (tty_s_index(path, &tty) && tty <= 2u) return 1;
    return strncmp(path, "/tmp/vbus", 9) == 0 || (strlen(path) >= 15 && strncmp(path, "/tmp/iems_north", 15) == 0);
}

static int allowlist_index(const iems_device_io_policy_t *policy, const char *path) {
    if (!policy || !policy->allowlist || !path) return -1;
    if (path[0] != '/' || strstr(path, "..") != NULL) return -1;
    for (size_t i = 0; i < policy->allowlist_count; i++) {
        if (policy->allowlist[i] && strcmp(policy->allowlist[i], path) == 0) return (int)i;
    }
    return -1;
}

static int path_allowed(const iems_device_io_policy_t *policy, const char *path) {
    return allowlist_index(policy, path) >= 0;
}

int iems_device_io_open_path(const iems_device_io_policy_t *policy, const char *path,
                                 int *out_fd, char *reason, size_t reason_size) {
    if (!policy || !path || !out_fd || policy->allowlist_count > IEMS_DEVICE_IO_MAX) {
        if (reason && reason_size) snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    *out_fd = -1;
    if (!path_allowed(policy, path) || iems_device_io_is_core_port(path)) {
        if (reason && reason_size) snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    int fd = open(path, O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        if (reason && reason_size) snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode)) {
        close(fd);
        if (reason && reason_size) snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    int flags = fcntl(fd, F_GETFD);
    if (flags < 0 || (flags & FD_CLOEXEC) == 0) {
        close(fd);
        if (reason && reason_size) snprintf(reason, reason_size, "internal");
        return -1;
    }
    *out_fd = fd;
    return 0;
}

typedef struct {
    const iems_device_io_policy_t *policy;
    int *out_fds;
    size_t max_fds;
    size_t opened;
    size_t granted;
    int failed;
    char *reason;
    size_t reason_size;
    int seen[IEMS_DEVICE_IO_MAX];
} iems_device_open_ctx_t;

static void set_reason(char *reason, size_t reason_size, const char *code) {
    if (reason && reason_size) snprintf(reason, reason_size, "%s", code);
}

static int open_granted_scope(void *ctx_v, const char *scope) {
    iems_device_open_ctx_t *ctx = (iems_device_open_ctx_t *)ctx_v;
    ctx->granted++;
    if (!scope || !scope[0]) {
        set_reason(ctx->reason, ctx->reason_size, "denied_policy");
        ctx->failed = 1;
        return 1;
    }
    int allow_idx = allowlist_index(ctx->policy, scope);
    if (allow_idx < 0 || iems_device_io_is_core_port(scope)) {
        set_reason(ctx->reason, ctx->reason_size, "denied_policy");
        ctx->failed = 1;
        return 1;
    }
    if (ctx->seen[allow_idx]) return 0;
    if (ctx->opened >= ctx->max_fds) {
        set_reason(ctx->reason, ctx->reason_size, "denied_policy");
        ctx->failed = 1;
        return 1;
    }
    int fd = -1;
    if (iems_device_io_open_path(ctx->policy, scope, &fd, ctx->reason, ctx->reason_size) != 0) {
        ctx->failed = 1;
        return 1;
    }
    ctx->out_fds[ctx->opened++] = fd;
    ctx->seen[allow_idx] = 1;
    return 0;
}

int iems_device_open_port(void *ctx, const app_host_device_open_request_t *req, int *out_fds,
                              size_t max_fds, char *reason, size_t reason_size) {
    if (!req || !req->app_id || !req->manifest || !req->grants || !out_fds ||
        max_fds == 0 || max_fds > APP_HOST_DEVICE_IO_MAX) {
        set_reason(reason, reason_size, "invalid");
        return -1;
    }
    if (!req->manifest->capabilities.device_io) return 0;
    const iems_device_io_policy_t *policy = ctx ? (const iems_device_io_policy_t *)ctx
                                                 : iems_device_io_default_policy();
    if (!policy || !policy->allowlist || policy->allowlist_count == 0 ||
        policy->allowlist_count > IEMS_DEVICE_IO_MAX) {
        set_reason(reason, reason_size, "denied_policy");
        return -1;
    }
    iems_device_open_ctx_t open_ctx = {
        .policy = policy,
        .out_fds = out_fds,
        .max_fds = max_fds,
        .opened = 0,
        .granted = 0,
        .failed = 0,
        .reason = reason,
        .reason_size = reason_size,
        .seen = {0},
    };
    int rc = app_grant_cache_for_each_scope(req->grants, req->app_id, "device_io",
                                            open_granted_scope, &open_ctx);
    if (open_ctx.failed || rc != 0) {
        for (size_t i = 0; i < open_ctx.opened; i++) {
            close(out_fds[i]);
            out_fds[i] = -1;
        }
        if (rc != 0 && !open_ctx.failed) set_reason(reason, reason_size, "internal");
        return -1;
    }
    if (open_ctx.granted == 0) {
        set_reason(reason, reason_size, "denied_not_granted");
        return -1;
    }
    return (int)open_ctx.opened;
}
