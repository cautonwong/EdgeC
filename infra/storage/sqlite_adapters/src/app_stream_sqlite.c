/**
 * @file app_stream_sqlite.c
 * @brief SQLite-backed app export stream over the SnF telemetry table.
 */

#include "app_stream_sqlite.h"

#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

#include "sqlite_service.h"

static int fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
}

static int ensure_cursor_table(sqlite3 *db) {
    return sqlite3_exec(db,
                        "CREATE TABLE IF NOT EXISTS app_stream_ack("
                        "app_id TEXT PRIMARY KEY, cursor INTEGER NOT NULL);",
                        NULL, NULL, NULL) == SQLITE_OK
               ? 0
               : -1;
}

static int read_acked_cursor(sqlite3 *db, const char *app_id, uint64_t *out) {
    *out = 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT cursor FROM app_stream_ack WHERE app_id = ?;", -1, &stmt,
                           NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        sqlite3_int64 value = sqlite3_column_int64(stmt, 0);
        if (value > 0) *out = (uint64_t)value;
    }
    sqlite3_finalize(stmt);
    return rc;
}

int app_stream_sqlite_pull(sqlite_svc_t *db, const char *app_id, uint64_t after_cursor,
                           uint32_t limit, app_stream_sqlite_row_t *out, size_t cap,
                           size_t *count, char *reason, size_t reason_size) {
    if (count) *count = 0;
    if (!db || !app_id || !app_id[0] || !out || !count || limit == 0 || limit > 64 || cap == 0) {
        return fail(reason, reason_size, "invalid");
    }
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    if (!raw || ensure_cursor_table(raw) != 0) return fail(reason, reason_size, "internal");
    uint64_t acked = 0;
    if (read_acked_cursor(raw, app_id, &acked) != 0) return fail(reason, reason_size, "internal");
    uint64_t floor = after_cursor > acked ? after_cursor : acked;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(raw,
                           "SELECT wall_ts_us, tag_id, val, q FROM telemetry "
                           "WHERE wall_ts_us > ? ORDER BY wall_ts_us ASC, tag_id ASC LIMIT ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return fail(reason, reason_size, "not_found");
    }
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)floor);
    sqlite3_bind_int(stmt, 2, (int)limit);
    size_t used = 0;
    while (used < cap && sqlite3_step(stmt) == SQLITE_ROW) {
        app_stream_sqlite_row_t *row = &out[used];
        memset(row, 0, sizeof(*row));
        row->cursor = (uint64_t)sqlite3_column_int64(stmt, 0);
        row->handle = (uint32_t)sqlite3_column_int64(stmt, 1);
        row->ts_ms = row->cursor / 1000ULL;
        row->value = sqlite3_column_double(stmt, 2);
        int q = sqlite3_column_int(stmt, 3);
        row->quality = q == 1 ? 1u : (q == 2 ? 2u : 0u);
        row->source_ts = row->ts_ms;
        used++;
    }
    sqlite3_finalize(stmt);
    *count = used;
    return 0;
}

int app_stream_sqlite_ack(sqlite_svc_t *db, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size) {
    if (!db || !app_id || !app_id[0]) return fail(reason, reason_size, "invalid");
    sqlite3 *raw = (sqlite3 *)sqlite_svc_get_db_handle(db);
    if (!raw || ensure_cursor_table(raw) != 0) return fail(reason, reason_size, "internal");
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(raw,
                           "INSERT INTO app_stream_ack(app_id, cursor) VALUES(?, ?) "
                           "ON CONFLICT(app_id) DO UPDATE SET cursor = "
                           "CASE WHEN app_stream_ack.cursor < excluded.cursor "
                           "THEN excluded.cursor ELSE app_stream_ack.cursor END;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return fail(reason, reason_size, "internal");
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)cursor);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : fail(reason, reason_size, "internal");
}
