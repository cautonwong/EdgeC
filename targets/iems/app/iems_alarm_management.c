/**
 * @file iems_alarm_management.c
 * @brief SQLite-backed alarm management rows (ratified contract v1.0).
 */

#include "iems_alarm_management.h"

#include <inttypes.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IEMS_ALARM_MGMT_LIMIT_MAX 1000u
#define IEMS_ALARM_MGMT_MS_PER_MINUTE 60000LL
#define IEMS_ALARM_MGMT_SELECT                                                                    \
    "SELECT id, ts_ms, level, source, code, message, active, acked, count, last_at_ms, "          \
    "silenced_until_ms, ack_by, ack_at_ms FROM iems_alarm_mgmt "

struct iems_alarm_store_s {
    sqlite3 *db;
};

static const char k_schema[] =
    "CREATE TABLE IF NOT EXISTS iems_alarm_mgmt ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "ts_ms INTEGER NOT NULL,"
    "level TEXT NOT NULL,"
    "source TEXT NOT NULL,"
    "code TEXT NOT NULL,"
    "message TEXT NOT NULL,"
    "active INTEGER NOT NULL,"
    "acked INTEGER NOT NULL,"
    "count INTEGER NOT NULL,"
    "last_at_ms INTEGER NOT NULL,"
    "silenced_until_ms INTEGER NOT NULL DEFAULT 0,"
    "ack_by TEXT NOT NULL DEFAULT '',"
    "ack_at_ms INTEGER NOT NULL DEFAULT 0);"
    "CREATE UNIQUE INDEX IF NOT EXISTS iems_alarm_mgmt_current "
    "ON iems_alarm_mgmt(source, code) WHERE active = 1;";

static int _fail(char *err, size_t err_size, const char *message) {
    if (err && err_size) snprintf(err, err_size, "%s", message ? message : "alarm store error");
    return IEMS_ALARM_STORE_ERROR;
}

static bool _fits(const char *text, size_t cap) {
    return text && strlen(text) < cap;
}

static void _copy_text(char *dst, size_t cap, const char *src) {
    snprintf(dst, cap, "%s", src ? src : "");
}

static uint8_t _state_of(int active, int acked, int64_t silenced_until_ms, int64_t now_ms) {
    if (!active) return IEMS_ALARM_MGMT_CLEARED;
    if (silenced_until_ms > now_ms) return IEMS_ALARM_MGMT_SILENCED;
    return acked ? IEMS_ALARM_MGMT_ACKED : IEMS_ALARM_MGMT_ACTIVE;
}

static int _row_from_stmt(sqlite3_stmt *stmt, int64_t now_ms, iems_alarm_mgmt_row_t *row) {
    memset(row, 0, sizeof(*row));
    row->id = (uint64_t)sqlite3_column_int64(stmt, 0);
    row->ts_ms = sqlite3_column_int64(stmt, 1);
    const char *text = (const char *)sqlite3_column_text(stmt, 2);
    if (!_fits(text ? text : "", sizeof(row->level))) return IEMS_ALARM_STORE_INVALID;
    _copy_text(row->level, sizeof(row->level), text);
    text = (const char *)sqlite3_column_text(stmt, 3);
    if (!_fits(text ? text : "", sizeof(row->source))) return IEMS_ALARM_STORE_INVALID;
    _copy_text(row->source, sizeof(row->source), text);
    text = (const char *)sqlite3_column_text(stmt, 4);
    if (!_fits(text ? text : "", sizeof(row->code))) return IEMS_ALARM_STORE_INVALID;
    _copy_text(row->code, sizeof(row->code), text);
    text = (const char *)sqlite3_column_text(stmt, 5);
    if (!_fits(text ? text : "", sizeof(row->message))) return IEMS_ALARM_STORE_INVALID;
    _copy_text(row->message, sizeof(row->message), text);
    text = (const char *)sqlite3_column_text(stmt, 11);
    if (!_fits(text ? text : "", sizeof(row->ack_by))) return IEMS_ALARM_STORE_INVALID;
    _copy_text(row->ack_by, sizeof(row->ack_by), text);
    row->count = (uint32_t)sqlite3_column_int64(stmt, 8);
    row->last_at_ms = sqlite3_column_int64(stmt, 9);
    row->silenced_until_ms = sqlite3_column_int64(stmt, 10);
    row->ack_at_ms = sqlite3_column_int64(stmt, 12);
    row->state = _state_of(sqlite3_column_int(stmt, 6), sqlite3_column_int(stmt, 7),
                           row->silenced_until_ms, now_ms);
    return IEMS_ALARM_STORE_OK;
}

/* Load the current row with this id; an archived id is NOT_FOUND. */
static int _load_current(sqlite3 *db, uint64_t id, int64_t now_ms, iems_alarm_mgmt_row_t *row) {
    char sql[512];
    snprintf(sql, sizeof(sql), "%sWHERE id = ? AND active = 1", IEMS_ALARM_MGMT_SELECT);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
    int rc = IEMS_ALARM_STORE_NOT_FOUND;
    if (sqlite3_step(stmt) == SQLITE_ROW) rc = _row_from_stmt(stmt, now_ms, row);
    sqlite3_finalize(stmt);
    return rc;
}

int iems_alarm_store_open(const char *db_path, iems_alarm_store_t **out, char *err,
                          size_t err_size) {
    if (err && err_size) err[0] = '\0';
    if (out) *out = NULL;
    if (!out || !db_path || db_path[0] == '\0') return _fail(err, err_size, "invalid db path");

    iems_alarm_store_t *store = calloc(1, sizeof(*store));
    if (!store) return _fail(err, err_size, "out of memory");
    int rc = sqlite3_open_v2(db_path, &store->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        char message[160];
        snprintf(message, sizeof(message), "cannot open %s: %s", db_path,
                 store->db ? sqlite3_errmsg(store->db) : "unknown error");
        if (store->db) sqlite3_close(store->db);
        free(store);
        return _fail(err, err_size, message);
    }
    sqlite3_busy_timeout(store->db, 2000);
    char *sql_err = NULL;
    if (sqlite3_exec(store->db, k_schema, NULL, NULL, &sql_err) != SQLITE_OK) {
        char message[192];
        snprintf(message, sizeof(message), "cannot create alarm schema: %s",
                 sql_err ? sql_err : "unknown error");
        sqlite3_free(sql_err);
        sqlite3_close(store->db);
        free(store);
        return _fail(err, err_size, message);
    }
    /* Best effort: a filesystem without WAL still works with the rollback log. */
    (void)sqlite3_exec(store->db, "PRAGMA journal_mode=WAL;", NULL, NULL, NULL);
    (void)sqlite3_exec(store->db, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
    *out = store;
    return IEMS_ALARM_STORE_OK;
}

void iems_alarm_store_close(iems_alarm_store_t *store) {
    if (!store) return;
    if (store->db) sqlite3_close(store->db);
    free(store);
}

static int _insert_row(iems_alarm_store_t *store, const char *source, const char *code,
                       const char *level, const char *message, int64_t now_ms,
                       int64_t silenced_until_ms) {
    static const char sql[] =
        "INSERT INTO iems_alarm_mgmt(ts_ms, level, source, code, message, active, acked, count, "
        "last_at_ms, silenced_until_ms) VALUES(?, ?, ?, ?, ?, 1, 0, 1, ?, ?)";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)now_ms);
    sqlite3_bind_text(stmt, 2, level, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, source, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 4, code, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 5, message, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 6, (sqlite3_int64)now_ms);
    sqlite3_bind_int64(stmt, 7, (sqlite3_int64)silenced_until_ms);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
    sqlite3_finalize(stmt);
    return rc;
}

static int _raise(iems_alarm_store_t *store, const char *source, uint32_t code, const char *level,
                  const char *message, int64_t now_ms, int initial) {
    if (!store || !_fits(source, sizeof(((iems_alarm_mgmt_row_t *)0)->source)) ||
        !_fits(level, sizeof(((iems_alarm_mgmt_row_t *)0)->level)) ||
        !_fits(message, sizeof(((iems_alarm_mgmt_row_t *)0)->message))) {
        return IEMS_ALARM_STORE_INVALID;
    }
    char code_text[IEMS_ALARM_MGMT_CODE_MAX];
    snprintf(code_text, sizeof(code_text), "%" PRIu32, code);

    static const char current_sql[] =
        "SELECT id, silenced_until_ms FROM iems_alarm_mgmt "
        "WHERE source = ? AND code = ? AND active = 1 LIMIT 1";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, current_sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_text(stmt, 1, source, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, code_text, -1, SQLITE_STATIC);
    int step = sqlite3_step(stmt);
    if (step == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(stmt, 0);
        int64_t silenced_until = sqlite3_column_int64(stmt, 1);
        sqlite3_finalize(stmt);
        int rc = IEMS_ALARM_STORE_ERROR;
        if (initial) {
            /* Startup reconciliation moves lastAt only, so a boot while the
             * row is silenced cannot double-bump count. */
            static const char reconcile_sql[] =
                "UPDATE iems_alarm_mgmt SET last_at_ms = ? WHERE id = ?";
            if (sqlite3_prepare_v2(store->db, reconcile_sql, -1, &stmt, NULL) != SQLITE_OK)
                return IEMS_ALARM_STORE_ERROR;
            sqlite3_bind_int64(stmt, 1, (sqlite3_int64)now_ms);
            sqlite3_bind_int64(stmt, 2, (sqlite3_int64)id);
            rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
        } else {
            int silenced = silenced_until > now_ms;
            static const char update_sql[] =
                "UPDATE iems_alarm_mgmt SET count = count + ?, last_at_ms = ?, "
                "silenced_until_ms = ? WHERE id = ?";
            if (sqlite3_prepare_v2(store->db, update_sql, -1, &stmt, NULL) != SQLITE_OK)
                return IEMS_ALARM_STORE_ERROR;
            sqlite3_bind_int(stmt, 1, silenced ? 1 : 0);
            sqlite3_bind_int64(stmt, 2, (sqlite3_int64)now_ms);
            sqlite3_bind_int64(stmt, 3, silenced ? (sqlite3_int64)silenced_until : 0);
            sqlite3_bind_int64(stmt, 4, (sqlite3_int64)id);
            rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
        }
        sqlite3_finalize(stmt);
        return rc;
    }
    sqlite3_finalize(stmt);
    if (step != SQLITE_DONE) return IEMS_ALARM_STORE_ERROR;

    /* A recovered row's window still covers this (source, code). */
    static const char window_sql[] =
        "SELECT MAX(silenced_until_ms) FROM iems_alarm_mgmt WHERE source = ? AND code = ?";
    if (sqlite3_prepare_v2(store->db, window_sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_text(stmt, 1, source, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, code_text, -1, SQLITE_STATIC);
    int64_t silenced_until = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) != SQLITE_NULL) {
        silenced_until = sqlite3_column_int64(stmt, 0);
        if (silenced_until <= now_ms) silenced_until = 0;
    }
    sqlite3_finalize(stmt);
    return _insert_row(store, source, code_text, level, message, now_ms, silenced_until);
}

int iems_alarm_store_raise(iems_alarm_store_t *store, const char *source, uint32_t code,
                           const char *level, const char *message, int64_t now_ms) {
    return _raise(store, source, code, level, message, now_ms, 0);
}

int iems_alarm_store_reconcile_raise(iems_alarm_store_t *store, const char *source, uint32_t code,
                                     const char *level, const char *message, int64_t now_ms) {
    return _raise(store, source, code, level, message, now_ms, 1);
}

/* Contract v1.0 bounded archive retention: expired cleared rows go first,
 * then only the newest IEMS_ALARM_MGMT_ARCHIVE_MAX_ROWS cleared rows remain. */
static int _prune_archive(iems_alarm_store_t *store, int64_t now_ms) {
    static const char expired_sql[] =
        "DELETE FROM iems_alarm_mgmt WHERE active = 0 AND last_at_ms < ?";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, expired_sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)(now_ms - IEMS_ALARM_MGMT_ARCHIVE_RETENTION_MS));
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
    sqlite3_finalize(stmt);
    if (rc != IEMS_ALARM_STORE_OK) return rc;

    static const char cap_sql[] =
        "DELETE FROM iems_alarm_mgmt WHERE active = 0 AND id NOT IN "
        "(SELECT id FROM iems_alarm_mgmt WHERE active = 0 ORDER BY id DESC LIMIT ?)";
    if (sqlite3_prepare_v2(store->db, cap_sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)IEMS_ALARM_MGMT_ARCHIVE_MAX_ROWS);
    rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
    sqlite3_finalize(stmt);
    return rc;
}

int iems_alarm_store_recover(iems_alarm_store_t *store, const char *source, uint32_t code,
                             int64_t now_ms) {
    if (!store || !source || source[0] == '\0') return IEMS_ALARM_STORE_INVALID;
    char code_text[IEMS_ALARM_MGMT_CODE_MAX];
    snprintf(code_text, sizeof(code_text), "%" PRIu32, code);
    static const char sql[] =
        "UPDATE iems_alarm_mgmt SET active = 0 WHERE source = ? AND code = ? AND active = 1";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_text(stmt, 1, source, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, code_text, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
    sqlite3_finalize(stmt);
    if (rc != IEMS_ALARM_STORE_OK) return rc;
    return _prune_archive(store, now_ms);
}

int iems_alarm_store_active_count_source(iems_alarm_store_t *store, const char *source,
                                         uint32_t *out_count) {
    if (!store || !source || source[0] == '\0' || !out_count) return IEMS_ALARM_STORE_INVALID;
    static const char sql[] =
        "SELECT COUNT(*) FROM iems_alarm_mgmt WHERE source = ? AND active = 1";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_text(stmt, 1, source, -1, SQLITE_STATIC);
    int rc = IEMS_ALARM_STORE_ERROR;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_count = (uint32_t)sqlite3_column_int64(stmt, 0);
        rc = IEMS_ALARM_STORE_OK;
    }
    sqlite3_finalize(stmt);
    return rc;
}

int iems_alarm_store_code_active(iems_alarm_store_t *store, const char *source, uint32_t code,
                                 int *active) {
    if (!store || !source || source[0] == '\0' || !active) return IEMS_ALARM_STORE_INVALID;
    char code_text[IEMS_ALARM_MGMT_CODE_MAX];
    snprintf(code_text, sizeof(code_text), "%" PRIu32, code);
    static const char sql[] =
        "SELECT 1 FROM iems_alarm_mgmt WHERE source = ? AND code = ? AND active = 1 LIMIT 1";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_text(stmt, 1, source, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, code_text, -1, SQLITE_STATIC);
    *active = sqlite3_step(stmt) == SQLITE_ROW ? 1 : 0;
    sqlite3_finalize(stmt);
    return IEMS_ALARM_STORE_OK;
}

int iems_alarm_store_ack(iems_alarm_store_t *store, uint64_t id, const char *actor,
                         int64_t now_ms, iems_alarm_mgmt_row_t *out) {
    if (!store || !_fits(actor, sizeof(((iems_alarm_mgmt_row_t *)0)->ack_by)))
        return IEMS_ALARM_STORE_INVALID;
    iems_alarm_mgmt_row_t row;
    int rc = _load_current(store->db, id, now_ms, &row);
    if (rc != IEMS_ALARM_STORE_OK) return rc;
    if (row.state == IEMS_ALARM_MGMT_ACTIVE) {
        static const char sql[] =
            "UPDATE iems_alarm_mgmt SET acked = 1, ack_by = ?, ack_at_ms = ? "
            "WHERE id = ? AND active = 1";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
            return IEMS_ALARM_STORE_ERROR;
        sqlite3_bind_text(stmt, 1, actor, -1, SQLITE_STATIC);
        sqlite3_bind_int64(stmt, 2, (sqlite3_int64)now_ms);
        sqlite3_bind_int64(stmt, 3, (sqlite3_int64)id);
        rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
        sqlite3_finalize(stmt);
        if (rc != IEMS_ALARM_STORE_OK) return rc;
        rc = _load_current(store->db, id, now_ms, &row);
        if (rc != IEMS_ALARM_STORE_OK) return rc;
    }
    if (out) *out = row;
    return IEMS_ALARM_STORE_OK;
}

int iems_alarm_store_silence(iems_alarm_store_t *store, uint64_t id, int64_t duration_minutes,
                             int64_t now_ms, iems_alarm_mgmt_row_t *out) {
    if (!store || duration_minutes <= 0) return IEMS_ALARM_STORE_INVALID;
    if (duration_minutes > (INT64_MAX - now_ms) / IEMS_ALARM_MGMT_MS_PER_MINUTE) {
        return IEMS_ALARM_STORE_INVALID;
    }
    iems_alarm_mgmt_row_t row;
    int rc = _load_current(store->db, id, now_ms, &row);
    if (rc != IEMS_ALARM_STORE_OK) return rc;
    int64_t until = now_ms + duration_minutes * IEMS_ALARM_MGMT_MS_PER_MINUTE;
    static const char sql[] = "UPDATE iems_alarm_mgmt SET silenced_until_ms = ? WHERE id = ?";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)until);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)id);
    rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
    sqlite3_finalize(stmt);
    if (rc != IEMS_ALARM_STORE_OK) return rc;
    rc = _load_current(store->db, id, now_ms, &row);
    if (rc != IEMS_ALARM_STORE_OK) return rc;
    if (out) *out = row;
    return IEMS_ALARM_STORE_OK;
}

int iems_alarm_store_unsilence(iems_alarm_store_t *store, uint64_t id, int64_t now_ms,
                               iems_alarm_mgmt_row_t *out) {
    if (!store) return IEMS_ALARM_STORE_INVALID;
    iems_alarm_mgmt_row_t row;
    int rc = _load_current(store->db, id, now_ms, &row);
    if (rc != IEMS_ALARM_STORE_OK) return rc;
    if (row.silenced_until_ms != 0) {
        static const char sql[] = "UPDATE iems_alarm_mgmt SET silenced_until_ms = 0 WHERE id = ?";
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
            return IEMS_ALARM_STORE_ERROR;
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
        rc = sqlite3_step(stmt) == SQLITE_DONE ? IEMS_ALARM_STORE_OK : IEMS_ALARM_STORE_ERROR;
        sqlite3_finalize(stmt);
        if (rc != IEMS_ALARM_STORE_OK) return rc;
        rc = _load_current(store->db, id, now_ms, &row);
        if (rc != IEMS_ALARM_STORE_OK) return rc;
    }
    if (out) *out = row;
    return IEMS_ALARM_STORE_OK;
}

int iems_alarm_store_query(iems_alarm_store_t *store, int archived, int64_t now_ms,
                           uint32_t limit, iems_alarm_mgmt_row_t *rows, uint32_t cap,
                           uint32_t *out_count) {
    if (out_count) *out_count = 0;
    if (!store || !rows || !out_count || cap == 0) return IEMS_ALARM_STORE_INVALID;
    if (limit == 0) limit = 1;
    if (limit > IEMS_ALARM_MGMT_LIMIT_MAX) limit = IEMS_ALARM_MGMT_LIMIT_MAX;
    if (limit > cap) limit = cap;
    char sql[512];
    snprintf(sql, sizeof(sql), "%sWHERE active = %d ORDER BY %s LIMIT ?", IEMS_ALARM_MGMT_SELECT,
             archived ? 0 : 1,
             archived ? "id DESC" : "last_at_ms DESC, id DESC");
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return IEMS_ALARM_STORE_ERROR;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)limit);
    uint32_t count = 0;
    int rc = IEMS_ALARM_STORE_OK;
    int step = SQLITE_DONE;
    while (count < limit && (step = sqlite3_step(stmt)) == SQLITE_ROW) {
        rc = _row_from_stmt(stmt, now_ms, &rows[count]);
        if (rc != IEMS_ALARM_STORE_OK) break;
        count++;
    }
    if (rc == IEMS_ALARM_STORE_OK && count < limit && step != SQLITE_DONE) {
        rc = IEMS_ALARM_STORE_ERROR;
    }
    sqlite3_finalize(stmt);
    *out_count = count;
    return rc;
}
