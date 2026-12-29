#ifndef EDGEOS_LAUNCHER_HELPER_REQUEST_H
#define EDGEOS_LAUNCHER_HELPER_REQUEST_H
/* Pure-software slice of #652: fixed-struct request a future tiny root
 * helper will accept from the (non-root) launcher. No arbitrary path or
 * command: app_id is a single path component under a compiled-in apps
 * root, uid/gid must be in the dedicated app range, and every flag is
 * allow-listed. Validation is side-effect free and unit-tested; the
 * privileged executor (setuid/mount/chown) still needs root E2E. */
#include <stddef.h>
#include <stdint.h>
#define HELPER_APP_ID_MAX 64
#define HELPER_UID_MIN 10000u
#define HELPER_UID_MAX 60000u
enum helper_op { HELPER_OP_NONE = 0, HELPER_OP_PREPARE_DATA_DIR = 1, HELPER_OP_MATERIALIZE_PAYLOAD = 2, HELPER_OP_SPAWN_APP = 3 };
enum helper_flags { HELPER_FLAG_RO_ROOT = 1u << 0, HELPER_FLAG_SECCOMP_MINIMAL = 1u << 1, HELPER_FLAG_SECCOMP_NATIVE = 1u << 2 };
#define HELPER_FLAGS_ALLOWED (HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_MINIMAL | HELPER_FLAG_SECCOMP_NATIVE)
typedef struct {
    uint32_t version; /* must be 1 */
    uint32_t op;      /* enum helper_op */
    uint32_t uid, gid;
    uint32_t flags;   /* subset of HELPER_FLAGS_ALLOWED */
    char app_id[HELPER_APP_ID_MAX]; /* NUL-terminated, [a-z0-9][a-z0-9_-]* */
} helper_request_t;
/* 0 ok, negative errno-style code on reject. */
int helper_request_validate(const helper_request_t *req);
/* Join apps_root + app_id into out; rejects traversal. 0 ok. */
int helper_app_dir(const char *apps_root, const char *app_id, char *out, size_t cap);
#endif
