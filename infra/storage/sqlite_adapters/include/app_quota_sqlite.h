/**
 * @file app_quota_sqlite.h
 * @brief Per-app KV storage with the manifest limits.storageKb quota.
 *
 * Replaces the old "storageKb is not supported yet" install rejection: the
 * limit is persisted in app_limits and enforced on every KV write, so a write
 * that would exceed the app's quota fails without evicting existing data.
 */
#ifndef APP_QUOTA_SQLITE_H
#define APP_QUOTA_SQLITE_H

#include <stddef.h>
#include <stdint.h>

struct sqlite_svc_s;
typedef struct sqlite_svc_s sqlite_svc_t;

#define APP_KV_VALUE_MAX 2047u /* aligned with APP_HOST_KV_VALUE_MAX / EDGE_APP_KV_VALUE_MAX */

/** Insert/replace one KV row; returns 0, -1 on quota/size/DB failure. */
int app_kv_put(sqlite_svc_t *db, const char *app_id, const char *key, const void *value,
               size_t len, char *reason, size_t reason_size);

/** Returns 1 and copies the value when found, 0 when absent, -1 on error. */
int app_kv_get(sqlite_svc_t *db, const char *app_id, const char *key, void *out, size_t cap,
               size_t *len);

/** Delete one KV row (idempotent); returns 0, -1 on bad args/DB failure. */
int app_kv_delete(sqlite_svc_t *db, const char *app_id, const char *key, char *reason,
                  size_t reason_size);

/** Current app_kv bytes for one app (0 when empty), or -1 on error. */
int64_t app_kv_usage(sqlite_svc_t *db, const char *app_id);

#endif /* APP_QUOTA_SQLITE_H */
