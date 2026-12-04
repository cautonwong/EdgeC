#include "app_tx_sqlite.h"

#include <signal.h>
#include <sqlite3.h>
#include <stdio.h>

#include "sqlite_service.h"

static bool s_crash_before_commit;

static sqlite3 *_db(sqlite_svc_t *svc) {
    return svc ? (sqlite3 *)sqlite_svc_get_db_handle(svc) : NULL;
}

int app_tx_begin(sqlite_svc_t *db) {
    sqlite3 *handle = _db(db);
    if (!handle) return -1;
    return sqlite3_exec(handle, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

int app_tx_commit(sqlite_svc_t *db, char *reason, size_t reason_size) {
    sqlite3 *handle = _db(db);
    if (!handle) return -1;
    if (app_tx_crash_injected()) {
        /* Crash after every write and before COMMIT: SQLite rolls the whole
         * transaction back on the next open. */
        (void)raise(SIGKILL);
    }
    if (sqlite3_exec(handle, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
        if (reason && reason_size) {
            snprintf(reason, reason_size, "commit: %s", sqlite3_errmsg(handle));
        }
        (void)sqlite3_exec(handle, "ROLLBACK;", NULL, NULL, NULL);
        return -1;
    }
    return 0;
}

void app_tx_rollback(sqlite_svc_t *db) {
    sqlite3 *handle = _db(db);
    if (handle) (void)sqlite3_exec(handle, "ROLLBACK;", NULL, NULL, NULL);
}

int app_tx_bump_grant_generation(sqlite_svc_t *db, uint64_t *out) {
    sqlite3 *handle = _db(db);
    if (!handle) return -1;
    if (sqlite3_exec(handle,
                     "INSERT INTO app_meta(key, val) VALUES('grant_generation', 1) "
                     "ON CONFLICT(key) DO UPDATE SET val = val + 1;",
                     NULL, NULL, NULL) != SQLITE_OK) {
        return -1;
    }
    if (!out) return 0;
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(handle, "SELECT val FROM app_meta WHERE key = 'grant_generation';", -1,
                           &stmt, NULL) != SQLITE_OK)
        return -1;
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) *out = (uint64_t)sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return rc == SQLITE_ROW ? 0 : -1;
}

void app_tx_set_crash_before_commit(bool enabled) {
    s_crash_before_commit = enabled;
}
bool app_tx_crash_injected(void) {
    return s_crash_before_commit;
}
