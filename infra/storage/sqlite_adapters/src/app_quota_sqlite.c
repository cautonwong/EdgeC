#include "app_quota_sqlite.h"

#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "domain_app_governance.h"
#include "sqlite_service.h"

static sqlite3 *_db(sqlite_svc_t *svc) {
    return svc ? (sqlite3 *)sqlite_svc_get_db_handle(svc) : NULL;
}

static int _fail(char *reason, size_t cap, const char *text) {
    if (reason && cap) snprintf(reason, cap, "%s", text);
    return -1;
}

static int _storage_kb(sqlite3 *db, const char *app_id, uint32_t *out) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "SELECT storage_kb FROM app_limits WHERE app_id = ?1;", -1, &stmt,
                           NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int found = 0;
    if (rc == SQLITE_ROW) {
        *out = (uint32_t)sqlite3_column_int64(stmt, 0);
        found = 1;
    }
    sqlite3_finalize(stmt);
    return rc == SQLITE_ROW || rc == SQLITE_DONE ? found : -1;
}

static int64_t _usage(sqlite3 *db, const char *app_id, const char *exclude_key) {
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "SELECT COALESCE(SUM(LENGTH(value)), 0) FROM app_kv "
                           "WHERE app_id = ?1 AND (?2 IS NULL OR key != ?2);",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    if (exclude_key) {
        sqlite3_bind_text(stmt, 2, exclude_key, -1, SQLITE_STATIC);
    } else {
        sqlite3_bind_null(stmt, 2);
    }
    int64_t usage = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) usage = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return usage;
}

int64_t app_kv_usage(sqlite_svc_t *db, const char *app_id) {
    sqlite3 *handle = _db(db);
    if (!handle || !app_id) return -1;
    return _usage(handle, app_id, NULL);
}

int app_kv_put(sqlite_svc_t *db, const char *app_id, const char *key, const void *value,
               size_t len, char *reason, size_t reason_size) {
    sqlite3 *handle = _db(db);
    if (!handle || !app_id || !key || !key[0] || (!value && len > 0)) {
        return _fail(reason, reason_size, "bad_args");
    }
    if (len > APP_KV_VALUE_MAX) return _fail(reason, reason_size, "value_too_large");

    uint32_t limit_kb = 0;
    int found = _storage_kb(handle, app_id, &limit_kb);
    if (found < 0) return _fail(reason, reason_size, "database_error");
    if (found == 0) return _fail(reason, reason_size, "storage_kb_not_configured");

    int64_t used = _usage(handle, app_id, key);
    if (used < 0) return _fail(reason, reason_size, "database_error");
    uint64_t add_kb = ((uint64_t)len + 1023u) / 1024u;
    uint64_t used_kb = ((uint64_t)used + 1023u) / 1024u;
    if (!app_gov_storage_quota_allows(used_kb, add_kb, limit_kb)) {
        return _fail(reason, reason_size, "denied_quota");
    }

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(handle,
                           "INSERT OR REPLACE INTO app_kv(app_id, key, value, updated_at) "
                           "VALUES(?1, ?2, ?3, ?4);",
                           -1, &stmt, NULL) != SQLITE_OK)
        return _fail(reason, reason_size, "database_error");
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, key, -1, SQLITE_STATIC);
    sqlite3_bind_blob(stmt, 3, value, (int)len, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)time(NULL));
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : _fail(reason, reason_size, "database_error");
}

int app_kv_get(sqlite_svc_t *db, const char *app_id, const char *key, void *out, size_t cap,
               size_t *len) {
    sqlite3 *handle = _db(db);
    if (!handle || !app_id || !key) return -1;
    if (len) *len = 0;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(handle, "SELECT value FROM app_kv WHERE app_id = ?1 AND key = ?2;", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, key, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int result = rc == SQLITE_ROW ? 1 : (rc == SQLITE_DONE ? 0 : -1);
    if (result == 1) {
        const void *blob = sqlite3_column_blob(stmt, 0);
        int bytes = sqlite3_column_bytes(stmt, 0);
        if (bytes > 0 && out && cap && (size_t)bytes <= cap) memcpy(out, blob, (size_t)bytes);
        if (len) *len = bytes >= 0 ? (size_t)bytes : 0;
    }
    sqlite3_finalize(stmt);
    return result;
}

int app_kv_delete(sqlite_svc_t *db, const char *app_id, const char *key, char *reason,
                  size_t reason_size) {
    sqlite3 *handle = _db(db);
    if (!handle || !app_id || !key || !key[0]) {
        return _fail(reason, reason_size, "bad_args");
    }
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(handle, "DELETE FROM app_kv WHERE app_id = ?1 AND key = ?2;", -1, &stmt,
                           NULL) != SQLITE_OK) {
        return _fail(reason, reason_size, "database_error");
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, key, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : _fail(reason, reason_size, "database_error");
}
