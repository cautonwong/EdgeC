/**
 * @file edge_device_io.c
 * @brief Shared device_io opener skeleton; see edge_device_io.h.
 *
 * Lifted verbatim from the DCU/IEMS copies, which differed only in the
 * default allowlist and the core-port predicate. Both stay product-owned.
 */
#include "edge_device_io.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int edge_device_io_tty_s_index(const char *path, unsigned *index) {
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

static int is_core_port(const edge_device_io_policy_t *policy, const char *path) {
    /* Fail closed: a policy without the product predicate opens nothing. */
    return !policy->is_core_port || policy->is_core_port(path);
}

static int allowlist_index(const edge_device_io_policy_t *policy, const char *path) {
    if (!policy || !policy->allowlist || !path) return -1;
    if (path[0] != '/' || strstr(path, "..") != NULL) return -1;
    for (size_t i = 0; i < policy->allowlist_count; i++) {
        if (policy->allowlist[i] && strcmp(policy->allowlist[i], path) == 0) return (int)i;
    }
    return -1;
}

static int path_allowed(const edge_device_io_policy_t *policy, const char *path) {
    return allowlist_index(policy, path) >= 0;
}

int edge_device_io_open_path(const edge_device_io_policy_t *policy, const char *path,
                             int *out_fd, char *reason, size_t reason_size) {
    if (!policy || !path || !out_fd || policy->allowlist_count > EDGE_DEVICE_IO_MAX) {
        if (reason && reason_size) snprintf(reason, reason_size, "denied_policy");
        return -1;
    }
    *out_fd = -1;
    if (!path_allowed(policy, path) || is_core_port(policy, path)) {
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
    const edge_device_io_policy_t *policy;
    int *out_fds;
    size_t max_fds;
    size_t opened;
    size_t granted;
    int failed;
    char *reason;
    size_t reason_size;
    int seen[EDGE_DEVICE_IO_MAX];
} edge_device_open_ctx_t;

static void set_reason(char *reason, size_t reason_size, const char *code) {
    if (reason && reason_size) snprintf(reason, reason_size, "%s", code);
}

static int open_granted_scope(void *ctx_v, const char *scope) {
    edge_device_open_ctx_t *ctx = (edge_device_open_ctx_t *)ctx_v;
    ctx->granted++;
    if (!scope || !scope[0]) {
        set_reason(ctx->reason, ctx->reason_size, "denied_policy");
        ctx->failed = 1;
        return 1;
    }
    int allow_idx = allowlist_index(ctx->policy, scope);
    if (allow_idx < 0 || is_core_port(ctx->policy, scope)) {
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
    if (edge_device_io_open_path(ctx->policy, scope, &fd, ctx->reason, ctx->reason_size) != 0) {
        ctx->failed = 1;
        return 1;
    }
    ctx->out_fds[ctx->opened++] = fd;
    ctx->seen[allow_idx] = 1;
    return 0;
}

int edge_device_io_open_port(const edge_device_io_policy_t *policy,
                             const edge_device_io_policy_t *default_policy,
                             const app_host_device_open_request_t *req, int *out_fds,
                             size_t max_fds, char *reason, size_t reason_size) {
    if (!req || !req->app_id || !req->manifest || !req->grants || !out_fds || max_fds == 0 ||
        max_fds > APP_HOST_DEVICE_IO_MAX) {
        set_reason(reason, reason_size, "invalid");
        return -1;
    }
    if (!req->manifest->capabilities.device_io) return 0;
    if (!policy) policy = default_policy;
    if (!policy || !policy->allowlist || policy->allowlist_count == 0 ||
        policy->allowlist_count > EDGE_DEVICE_IO_MAX) {
        set_reason(reason, reason_size, "denied_policy");
        return -1;
    }
    edge_device_open_ctx_t open_ctx = {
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
