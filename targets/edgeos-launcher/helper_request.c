#include "helper_request.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
static int app_id_ok(const char *s) {
    if (!s || !s[0]) return 0;
    for (size_t i = 0; i < HELPER_APP_ID_MAX; i++) {
        char c = s[i];
        if (c == '\0') return i > 0;
        int ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (i > 0 && (c == '_' || c == '-'));
        if (!ok) return 0;
    }
    return 0; /* no NUL within bound */
}
int helper_request_validate(const helper_request_t *r) {
    if (!r) return -EINVAL;
    if (r->version != 1) return -EPROTONOSUPPORT;
    if (r->op != HELPER_OP_PREPARE_DATA_DIR && r->op != HELPER_OP_MATERIALIZE_PAYLOAD &&
        r->op != HELPER_OP_SPAWN_APP) return -EINVAL;
    if (r->uid < HELPER_UID_MIN || r->uid > HELPER_UID_MAX) return -EPERM;
    if (r->gid < HELPER_UID_MIN || r->gid > HELPER_UID_MAX) return -EPERM;
    if (r->flags & ~(uint32_t)HELPER_FLAGS_ALLOWED) return -EINVAL;
    if ((r->flags & HELPER_FLAG_SECCOMP_MINIMAL) && (r->flags & HELPER_FLAG_SECCOMP_NATIVE))
        return -EINVAL;
    if (!app_id_ok(r->app_id)) return -EINVAL;
    return 0;
}
int helper_app_dir(const char *apps_root, const char *app_id, char *out, size_t cap) {
    if (!apps_root || apps_root[0] != '/' || !out || cap == 0) return -EINVAL;
    if (strstr(apps_root, "..")) return -EINVAL;
    if (!app_id_ok(app_id)) return -EINVAL;
    int n = snprintf(out, cap, "%s/%s", apps_root, app_id);
    if (n < 0 || (size_t)n >= cap) return -ENAMETOOLONG;
    return 0;
}
