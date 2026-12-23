/**
 * @file app_stream_sqlite.c
 * @brief SQLite-backed app export stream over SnF and DCU telemetry tables.
 */

#include "app_stream_sqlite.h"

#include <sqlite3.h>
#include <stdio.h>
#include <string.h>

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
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        sqlite3_int64 value = sqlite3_column_int64(stmt, 0);
        if (value > 0) *out = (uint64_t)value;
    }
    sqlite3_finalize(stmt);
    return 0;
}

static int has_column(const char *cols, const char *name) {
    size_t n = strlen(name);
    const char *p = cols;
    while ((p = strstr(p, name)) != NULL) {
        int left = p == cols || p[-1] == ',';
        int right = p[n] == ',' || p[n] == '\0';
        if (left && right) return 1;
        p += n;
    }
    return 0;
}

static int detect_schema(sqlite3 *db, app_stream_schema_t requested,
                         app_stream_schema_t *out, char *reason, size_t reason_size) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(telemetry);", -1, &stmt, NULL) != SQLITE_OK) {
        return fail(reason, reason_size, "not_found");
    }
    char cols[192] = "";
    size_t used = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *name = sqlite3_column_text(stmt, 1);
        if (!name) continue;
        size_t len = strlen((const char *)name);
        if (used + len + 2 >= sizeof(cols)) break;
        if (used) cols[used++] = ',';
        memcpy(cols + used, name, len);
        used += len;
        cols[used] = '\0';
    }
    sqlite3_finalize(stmt);
    int snf = has_column(cols, "wall_ts_us") && has_column(cols, "val") && has_column(cols, "q");
    int dcu = has_column(cols, "timestamp") && has_column(cols, "value") &&
              has_column(cols, "quality");
    if (requested == APP_STREAM_SCHEMA_SNF) {
        if (!snf) return fail(reason, reason_size, "not_found");
        *out = APP_STREAM_SCHEMA_SNF;
        return 0;
    }
    if (requested == APP_STREAM_SCHEMA_DCU) {
        if (!dcu) return fail(reason, reason_size, "not_found");
        *out = APP_STREAM_SCHEMA_DCU;
        return 0;
    }
    if (snf) {
        *out = APP_STREAM_SCHEMA_SNF;
        return 0;
    }
    if (dcu) {
        *out = APP_STREAM_SCHEMA_DCU;
        return 0;
    }
    return fail(reason, reason_size, "not_found");
}

static int build_pull_sql(sqlite3 *db, app_stream_schema_t schema, size_t allowed_count,
                          char **sql_out, char *reason, size_t reason_size) {
    sqlite3_str *sql = sqlite3_str_new(db);
    if (!sql) return fail(reason, reason_size, "internal");
    if (schema == APP_STREAM_SCHEMA_DCU) {
        sqlite3_str_appendall(
            sql, "WITH ordered AS (SELECT \"timestamp\" AS ts_col, tag_id, value AS value_col, "
                 "quality AS q_col, ROW_NUMBER() OVER (ORDER BY \"timestamp\" ASC, rowid ASC) AS "
                 "seq FROM telemetry WHERE tag_id IN (");
    } else {
        sqlite3_str_appendall(
            sql, "WITH ordered AS (SELECT wall_ts_us AS ts_col, tag_id, val AS value_col, q AS "
                 "q_col, ROW_NUMBER() OVER (ORDER BY wall_ts_us ASC, tag_id ASC) AS seq FROM "
                 "telemetry WHERE tag_id IN (");
    }
    for (size_t i = 0; i < allowed_count; i++) {
        if (i) sqlite3_str_appendall(sql, ",");
        sqlite3_str_appendall(sql, "?");
    }
    sqlite3_str_appendall(
        sql, ")) SELECT seq, ts_col, tag_id, value_col, q_col FROM ordered WHERE seq > ? "
             "ORDER BY seq ASC LIMIT ?;");
    if (sqlite3_str_errcode(sql) != SQLITE_OK) {
        sqlite3_free(sqlite3_str_finish(sql));
        return fail(reason, reason_size, "internal");
    }
    char *text = sqlite3_str_finish(sql);
    if (!text) return fail(reason, reason_size, "internal");
    *sql_out = text;
    return 0;
}

int app_stream_sqlite_pull(struct sqlite3 *db, app_stream_schema_t schema,
                           const uint32_t *allowed_handles, size_t allowed_count,
                           const char *app_id, uint64_t after_cursor, uint32_t limit,
                           app_stream_sqlite_row_t *out, size_t cap, size_t *count, char *reason,
                           size_t reason_size) {
    if (count) *count = 0;
    if (!db || !app_id || !app_id[0] || !out || !count || !allowed_handles || allowed_count == 0 ||
        limit == 0 || limit > 64 || cap == 0) {
        return fail(reason, reason_size, "invalid");
    }
    app_stream_schema_t resolved = APP_STREAM_SCHEMA_AUTO;
    if (detect_schema(db, schema, &resolved, reason, reason_size) != 0) return -1;
    if (ensure_cursor_table(db) != 0) return fail(reason, reason_size, "internal");
    uint64_t acked = 0;
    if (read_acked_cursor(db, app_id, &acked) != 0) return fail(reason, reason_size, "internal");
    uint64_t floor = after_cursor > acked ? after_cursor : acked;
    sqlite3_int64 floor_sql = floor > (uint64_t)INT64_MAX ? INT64_MAX : (sqlite3_int64)floor;

    char *sql = NULL;
    if (build_pull_sql(db, resolved, allowed_count, &sql, reason, reason_size) != 0) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        sqlite3_free(sql);
        return fail(reason, reason_size, "internal");
    }
    sqlite3_free(sql);
    int bind_index = 1;
    for (size_t i = 0; i < allowed_count; i++) {
        sqlite3_bind_int64(stmt, bind_index++, (sqlite3_int64)allowed_handles[i]);
    }
    sqlite3_bind_int64(stmt, bind_index++, floor_sql);
    sqlite3_bind_int(stmt, bind_index, (int)limit);

    size_t used = 0;
    while (used < cap && sqlite3_step(stmt) == SQLITE_ROW) {
        app_stream_sqlite_row_t *row = &out[used];
        memset(row, 0, sizeof(*row));
        row->cursor = (uint64_t)sqlite3_column_int64(stmt, 0);
        sqlite3_int64 ts = sqlite3_column_int64(stmt, 1);
        row->ts_ms = resolved == APP_STREAM_SCHEMA_DCU ? (uint64_t)ts * 1000ULL
                                                       : (uint64_t)ts / 1000ULL;
        row->handle = (uint32_t)sqlite3_column_int64(stmt, 2);
        row->value = sqlite3_column_double(stmt, 3);
        int q = sqlite3_column_int(stmt, 4);
        row->quality = q == 1 ? 1u : (q == 2 ? 2u : 0u);
        row->source_ts = row->ts_ms;
        used++;
    }
    sqlite3_finalize(stmt);
    *count = used;
    return 0;
}

int app_stream_sqlite_ack(struct sqlite3 *db, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size) {
    if (!db || !app_id || !app_id[0]) return fail(reason, reason_size, "invalid");
    if (ensure_cursor_table(db) != 0) return fail(reason, reason_size, "internal");
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO app_stream_ack(app_id, cursor) VALUES(?, ?) "
                           "ON CONFLICT(app_id) DO UPDATE SET cursor = "
                           "CASE WHEN app_stream_ack.cursor < excluded.cursor "
                           "THEN excluded.cursor ELSE app_stream_ack.cursor END;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return fail(reason, reason_size, "internal");
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_int64 value = cursor > (uint64_t)INT64_MAX ? INT64_MAX : (sqlite3_int64)cursor;
    sqlite3_bind_int64(stmt, 2, value);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : fail(reason, reason_size, "internal");
}
