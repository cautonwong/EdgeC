#include "helper_request.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "edgeos/app_manifest.h"

/* Single path component; grammar matches edge_launcher_spec.c valid_app_id()
 * and eapp_verify.c eapp_app_id_valid(): [a-zA-Z0-9_.-], non-empty,
 * length < HELPER_APP_ID_MAX, not "." and no "..". */
static int app_id_ok(const char *s) {
    if (!s || !s[0]) return 0;
    size_t len = 0;
    while (len < HELPER_APP_ID_MAX && s[len] != '\0') len++;
    if (len == 0 || len >= HELPER_APP_ID_MAX) return 0;
    if (strcmp(s, ".") == 0 || strstr(s, "..") != NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == '.') {
            continue;
        }
        return 0;
    }
    return 1;
}

static int path_char_ok(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == '.' || c == '/';
}

int helper_data_dir_text_valid(const char *path) {
    if (!path || path[0] != '/') return 0;
    size_t len = strnlen(path, HELPER_PATH_MAX);
    if (len == 0 || len >= HELPER_PATH_MAX) return 0;
    if (strcmp(path, "/") == 0) return 0;
    if (path[len - 1] == '/') return 0;
    if (strstr(path, "//") != NULL) return 0;
    for (size_t i = 0; i < len; i++) {
        if (!path_char_ok(path[i])) return 0;
    }
    const char *p = path + 1;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t clen = slash ? (size_t)(slash - p) : strlen(p);
        if (clen == 0) return 0;
        if (clen == 1 && p[0] == '.') return 0;
        if (clen == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (!slash) break;
        p = slash + 1;
    }
    return 1;
}

int helper_data_dir_match_root(const char *data_dir, const char *root, const char **leaf_out) {
    if (!data_dir || !root || root[0] != '/') return 0;
    size_t root_len = strnlen(root, HELPER_PATH_MAX);
    if (root_len == 0 || root_len >= HELPER_PATH_MAX) return 0;
    while (root_len > 1 && root[root_len - 1] == '/') root_len--;
    size_t dir_len = strnlen(data_dir, HELPER_PATH_MAX);
    if (dir_len >= HELPER_PATH_MAX || dir_len <= root_len + 1) return 0;
    if (memcmp(data_dir, root, root_len) != 0) return 0;
    if (data_dir[root_len] != '/') return 0;
    const char *leaf = data_dir + root_len + 1;
    if (strchr(leaf, '/') != NULL) return 0;
    if (strcmp(leaf, ".") == 0 || strcmp(leaf, "..") == 0) return 0;
    if (leaf_out) *leaf_out = leaf;
    return 1;
}

int helper_data_dir_under_any(const char *data_dir, const char *const roots[], size_t root_count,
                              const char **leaf_out) {
    if (!data_dir || !roots) return 0;
    for (size_t i = 0; i < root_count; i++) {
        if (helper_data_dir_match_root(data_dir, roots[i], leaf_out)) return 1;
    }
    return 0;
}

int helper_egress_entry_allowed(const char *entry, const char *operator_allow) {
    if (!entry || !operator_allow || !operator_allow[0]) return 0;
    size_t entry_host_len = 0;
    uint16_t entry_port = 0;
    if (!app_manifest_egress_entry_split_n(entry, strlen(entry), &entry_host_len, &entry_port)) {
        return 0;
    }
    const char *p = operator_allow;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        size_t policy_host_len = 0;
        uint16_t policy_port = 0;
        if (app_manifest_egress_entry_split_n(p, len, &policy_host_len, &policy_port) &&
            policy_host_len == entry_host_len && policy_port == entry_port &&
            memcmp(p, entry, entry_host_len) == 0) {
            return 1;
        }
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

int helper_cgroup_path_allowed(const char *app_id, const char *cgroup_path) {
    if (!app_id || !app_id[0] || !cgroup_path) return 0;
    if (cgroup_path[0] == '\0') return 1;
    char expected[HELPER_APP_ID_MAX + 16];
    int n = snprintf(expected, sizeof(expected), "edgeos/%s", app_id);
    if (n <= 0 || (size_t)n >= sizeof(expected)) return 0;
    return strcmp(cgroup_path, expected) == 0;
}

int helper_data_dir_under_root_for_app(const char *data_dir, const char *const roots[],
                                       size_t root_count, const char *app_id) {
    if (!data_dir || !data_dir[0] || !app_id || !app_id[0]) return 0;
    const char *leaf = NULL;
    if (!helper_data_dir_under_any(data_dir, roots, root_count, &leaf)) return 0;
    return leaf && strcmp(leaf, app_id) == 0;
}

static int all_zero(const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (data[i] != 0) return 0;
    }
    return 1;
}

int helper_request_validate(const helper_request_t *r) {
    if (!r) return -EINVAL;
    if (r->magic != HELPER_MAGIC) return -EPROTONOSUPPORT;
    if (r->version != HELPER_VERSION) return -EPROTONOSUPPORT;
    if (r->reserved != 0 || r->reserved2 != 0) return -EINVAL;
    if (r->error_code != 0) return -EINVAL;
    switch (r->op) {
    case HELPER_OP_PING:
    case HELPER_OP_PREPARE_DATA_DIR:
    case HELPER_OP_QUERY_USAGE:
    case HELPER_OP_SPAWN:
    case HELPER_OP_TERMINATE:
    case HELPER_OP_KILL:
        break;
    default:
        return -EINVAL;
    }
    if (r->uid < HELPER_UID_MIN || r->uid > HELPER_UID_MAX) return -EPERM;
    if (r->gid < HELPER_UID_MIN || r->gid > HELPER_UID_MAX) return -EPERM;
    if (r->flags & ~(uint32_t)HELPER_FLAGS_ALLOWED) return -EINVAL;
    if ((r->flags & HELPER_FLAG_SECCOMP_MINIMAL) && (r->flags & HELPER_FLAG_SECCOMP_NATIVE)) {
        return -EINVAL;
    }
    if (!app_id_ok(r->app_id)) return -EINVAL;
    if (r->data_dir[0] != '\0' && !helper_data_dir_text_valid(r->data_dir)) return -EINVAL;
    if (r->fd_count > HELPER_FD_MAX) return -EINVAL;
    if (r->argv_count > HELPER_ARG_MAX || r->env_count > HELPER_ARG_MAX) return -EINVAL;
    if (r->egress_count > HELPER_EGRESS_MAX) return -EINVAL;
    if (r->payload_len > HELPER_WIRE_MAX - sizeof(*r)) return -EMSGSIZE;
    if (r->op != HELPER_OP_SPAWN) {
        if (r->target_kind != HELPER_TARGET_NONE) return -EINVAL;
        if (r->argv_count != 0 || r->env_count != 0 || r->egress_count != 0 ||
            r->fd_count != 0 || r->exclude_fd != 0 || r->payload_len != 0) {
            return -EINVAL;
        }
        if (!all_zero(r->sha256, sizeof(r->sha256))) return -EINVAL;
        return 0;
    }
    if (r->target_kind != HELPER_TARGET_APP_HOST && r->target_kind != HELPER_TARGET_NATIVE_MEMFD &&
        r->target_kind != HELPER_TARGET_SIDECAR_PAYLOAD &&
        r->target_kind != HELPER_TARGET_APP_HOST_SCRIPT) {
        return -EINVAL;
    }
    int needs_sha = r->target_kind == HELPER_TARGET_NATIVE_MEMFD ||
                    r->target_kind == HELPER_TARGET_SIDECAR_PAYLOAD ||
                    r->target_kind == HELPER_TARGET_APP_HOST_SCRIPT;
    if (needs_sha == all_zero(r->sha256, sizeof(r->sha256))) return -EINVAL;
    if (edge_launcher_validate_spec(&r->spec) != EDGEC_LAUNCH_OK) return -EINVAL;
    if (strncmp(r->spec.app_id, r->app_id, sizeof(r->app_id)) != 0) return -EINVAL;
    if (strncmp(r->spec.data_dir, r->data_dir, sizeof(r->data_dir)) != 0) return -EINVAL;
    if (!helper_cgroup_path_allowed(r->app_id, r->spec.cgroup_path)) return -EINVAL;
    if (r->spec.uid != r->uid || r->spec.gid != r->gid) return -EINVAL;
    if (r->spec.argv_count != r->argv_count || r->spec.env_count != r->env_count) return -EINVAL;
    if (r->spec.fd_count != r->fd_count) return -EINVAL;
    if (r->target_kind == HELPER_TARGET_APP_HOST_SCRIPT) {
        if (r->exclude_fd <= EDGEC_LAUNCH_FD_BASE ||
            r->exclude_fd >= EDGEC_LAUNCH_FD_BASE + r->fd_count) {
            return -EINVAL;
        }
    } else if (r->exclude_fd != 0) {
        return -EINVAL;
    }
    int native_target = r->target_kind == HELPER_TARGET_NATIVE_MEMFD;
    if (native_target) {
        if (r->spec.seccomp_profile != EDGEC_LAUNCH_SECCOMP_MINIMAL ||
            !(r->flags & HELPER_FLAG_SECCOMP_NATIVE) ||
            (r->flags & HELPER_FLAG_SECCOMP_MINIMAL)) {
            return -EINVAL;
        }
    } else if (r->spec.seccomp_profile == EDGEC_LAUNCH_SECCOMP_MINIMAL) {
        if (!(r->flags & HELPER_FLAG_SECCOMP_MINIMAL) ||
            (r->flags & HELPER_FLAG_SECCOMP_NATIVE)) {
            return -EINVAL;
        }
    } else if (r->flags & (HELPER_FLAG_SECCOMP_MINIMAL | HELPER_FLAG_SECCOMP_NATIVE)) {
        return -EINVAL;
    }
    return 0;
}

static int tail_string(const uint8_t *tail, size_t tail_len, size_t *off, size_t max_len,
                       const char **out) {
    if (*off >= tail_len) return -EINVAL;
    const char *s = (const char *)(tail + *off);
    size_t room = tail_len - *off;
    size_t slen = strnlen(s, room);
    if (slen == room) return -EINVAL;
    if (slen > max_len) return -EMSGSIZE;
    *out = s;
    *off += slen + 1;
    return 0;
}

int helper_tail_parse(const helper_request_t *req, const uint8_t *tail, size_t tail_len,
                      helper_tail_strings_t *out) {
    if (!req || !out) return -EINVAL;
    if (tail_len != req->payload_len) return -EINVAL;
    if (sizeof(*req) + tail_len > HELPER_WIRE_MAX) return -EMSGSIZE;
    memset(out, 0, sizeof(*out));
    if (req->op != HELPER_OP_SPAWN) return tail_len == 0 ? 0 : -EINVAL;
    if (tail_len > 0 && !tail) return -EINVAL;
    size_t off = 0;
    for (uint32_t i = 0; i < req->argv_count; i++) {
        int rc = tail_string(tail, tail_len, &off, HELPER_ARG_BYTES_MAX, &out->argv[i]);
        if (rc != 0) return rc;
    }
    for (uint32_t i = 0; i < req->env_count; i++) {
        int rc = tail_string(tail, tail_len, &off, HELPER_ARG_BYTES_MAX, &out->env[i]);
        if (rc != 0) return rc;
        if (edge_launcher_env_entry_valid(out->env[i]) != EDGEC_LAUNCH_OK) return -EINVAL;
    }
    for (uint32_t i = 0; i < req->egress_count; i++) {
        int rc = tail_string(tail, tail_len, &off, APP_SPEC_EGRESS_HOST_SIZE - 1u, &out->egress[i]);
        if (rc != 0) return rc;
        if (!app_manifest_egress_entry_valid(out->egress[i])) return -EINVAL;
    }
    return off == tail_len ? 0 : -EINVAL;
}

int helper_app_dir(const char *apps_root, const char *app_id, char *out, size_t cap) {
    if (!apps_root || apps_root[0] != '/' || !out || cap == 0) return -EINVAL;
    if (strstr(apps_root, "..")) return -EINVAL;
    if (!app_id_ok(app_id)) return -EINVAL;
    int n = snprintf(out, cap, "%s/%s", apps_root, app_id);
    if (n < 0 || (size_t)n >= cap) return -ENAMETOOLONG;
    return 0;
}
