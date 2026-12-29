/**
 * @file app_stream_sqlite.c
 * @brief Durable-bookmark SQLite app export stream over SnF and DCU telemetry.
 */

#include "app_stream_sqlite.h"

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    sqlite3_int64 ts;
    sqlite3_int64 tie_key;
} stream_meta_t;

typedef struct {
    sqlite3_int64 acked_cursor;
    sqlite3_int64 acked_ts;
    sqlite3_int64 acked_key;
    int has_acked;
    sqlite3_int64 next_cursor;
} stream_state_t;

static int fail(char *reason, size_t cap, const char *code) {
    if (reason && cap) snprintf(reason, cap, "%s", code);
    return -1;
}

static int exec_sql(sqlite3 *db, const char *sql) {
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

static int ensure_schema(sqlite3 *db) {
    const char *sql =
        "CREATE TABLE IF NOT EXISTS app_stream_state("
        "app_id TEXT PRIMARY KEY, acked_cursor INTEGER NOT NULL, acked_ts INTEGER NOT NULL, "
        "acked_key INTEGER NOT NULL, has_acked INTEGER NOT NULL, next_cursor INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS app_stream_cursor("
        "app_id TEXT NOT NULL, cursor INTEGER NOT NULL, ts INTEGER NOT NULL, "
        "tie_key INTEGER NOT NULL, PRIMARY KEY(app_id, cursor));"
        "CREATE INDEX IF NOT EXISTS idx_app_stream_cursor_pos "
        "ON app_stream_cursor(app_id, ts, tie_key);";
    return exec_sql(db, sql);
}

static int ensure_state(sqlite3 *db, const char *app_id) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR IGNORE INTO app_stream_state"
                           "(app_id, acked_cursor, acked_ts, acked_key, has_acked, next_cursor) "
                           "VALUES(?, 0, 0, 0, 0, 1);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int fin = sqlite3_finalize(stmt);
    return rc == SQLITE_DONE && fin == SQLITE_OK ? 0 : -1;
}

static int load_state(sqlite3 *db, const char *app_id, stream_state_t *out) {
    memset(out, 0, sizeof(*out));
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT acked_cursor, acked_ts, acked_key, has_acked, next_cursor "
                           "FROM app_stream_state WHERE app_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int ok = 0;
    if (rc == SQLITE_ROW) {
        out->acked_cursor = sqlite3_column_int64(stmt, 0);
        out->acked_ts = sqlite3_column_int64(stmt, 1);
        out->acked_key = sqlite3_column_int64(stmt, 2);
        out->has_acked = sqlite3_column_int(stmt, 3);
        out->next_cursor = sqlite3_column_int64(stmt, 4);
        if (out->next_cursor < 1) out->next_cursor = 1;
        int rc2 = sqlite3_step(stmt);
        ok = rc2 == SQLITE_DONE;
    }
    int fin = sqlite3_finalize(stmt);
    return ok && fin == SQLITE_OK ? 0 : -1;
}

static int lookup_cursor_pos(sqlite3 *db, const char *app_id, sqlite3_int64 cursor,
                             sqlite3_int64 *ts, sqlite3_int64 *key, int *found) {
    *found = 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT ts, tie_key FROM app_stream_cursor "
                           "WHERE app_id = ? AND cursor = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, cursor);
    int rc = sqlite3_step(stmt);
    int ok = 1;
    if (rc == SQLITE_ROW) {
        *ts = sqlite3_column_int64(stmt, 0);
        *key = sqlite3_column_int64(stmt, 1);
        *found = 1;
        ok = sqlite3_step(stmt) == SQLITE_DONE;
    } else if (rc != SQLITE_DONE) {
        ok = 0;
    }
    int fin = sqlite3_finalize(stmt);
    return ok && fin == SQLITE_OK ? 0 : -1;
}

static int lookup_cursor_by_pos(sqlite3 *db, const char *app_id, sqlite3_int64 ts,
                                sqlite3_int64 key, sqlite3_int64 *cursor, int *found) {
    *found = 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT cursor FROM app_stream_cursor "
                           "WHERE app_id = ? AND ts = ? AND tie_key = ? "
                           "ORDER BY cursor ASC LIMIT 1;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, ts);
    sqlite3_bind_int64(stmt, 3, key);
    int rc = sqlite3_step(stmt);
    int ok = 1;
    if (rc == SQLITE_ROW) {
        *cursor = sqlite3_column_int64(stmt, 0);
        *found = 1;
        ok = sqlite3_step(stmt) == SQLITE_DONE;
    } else if (rc != SQLITE_DONE) {
        ok = 0;
    }
    int fin = sqlite3_finalize(stmt);
    return ok && fin == SQLITE_OK ? 0 : -1;
}

static int insert_cursor(sqlite3 *db, const char *app_id, sqlite3_int64 cursor,
                         sqlite3_int64 ts, sqlite3_int64 key) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO app_stream_cursor(app_id, cursor, ts, tie_key) "
                           "VALUES(?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 2, cursor);
    sqlite3_bind_int64(stmt, 3, ts);
    sqlite3_bind_int64(stmt, 4, key);
    int rc = sqlite3_step(stmt);
    int fin = sqlite3_finalize(stmt);
    return rc == SQLITE_DONE && fin == SQLITE_OK ? 0 : -1;
}

static int update_next_cursor(sqlite3 *db, const char *app_id, sqlite3_int64 next_cursor) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "UPDATE app_stream_state SET next_cursor = ? WHERE app_id = ?;", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int64(stmt, 1, next_cursor);
    sqlite3_bind_text(stmt, 2, app_id, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    int fin = sqlite3_finalize(stmt);
    return rc == SQLITE_DONE && fin == SQLITE_OK ? 0 : -1;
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

/* Column list of one table as "a,b,c" (empty when the table is absent). */
static int table_columns(sqlite3 *db, const char *table, char *cols, size_t cap) {
    char sql[96];
    snprintf(sql, sizeof(sql), "PRAGMA table_info(%s);", table);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    cols[0] = '\0';
    size_t used = 0;
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        const unsigned char *name = sqlite3_column_text(stmt, 1);
        if (!name) continue;
        size_t len = strlen((const char *)name);
        if (used + len + 2 < cap) {
            if (used) cols[used++] = ',';
            memcpy(cols + used, name, len);
            used += len;
            cols[used] = '\0';
        }
    }
    int fin = sqlite3_finalize(stmt);
    return rc == SQLITE_DONE && fin == SQLITE_OK ? 0 : -1;
}

/* DCU history lives in dcu_telemetry_history; telemetry in the same DB file
 * belongs to sqlite_service's SnF migrations. A legacy DCU-only DB may still
 * carry the history in telemetry with the old columns, so DCU resolution
 * falls back to that. AUTO prefers the DCU table: the DCU product DB
 * contains both tables and its stream must read DCU history, not the SnF
 * northbound queue. */
static int detect_schema(sqlite3 *db, app_stream_schema_t requested,
                         app_stream_schema_t *out, const char **table_out, char *reason,
                         size_t reason_size) {
    char cols[192] = "";
    char dcu_cols[192] = "";
    if (table_columns(db, "telemetry", cols, sizeof(cols)) != 0 ||
        table_columns(db, "dcu_telemetry_history", dcu_cols, sizeof(dcu_cols)) != 0) {
        return fail(reason, reason_size, "internal");
    }
    int snf = has_column(cols, "wall_ts_us") && has_column(cols, "val") && has_column(cols, "q");
    int dcu_legacy = has_column(cols, "timestamp") && has_column(cols, "value") &&
                     has_column(cols, "quality");
    int dcu = has_column(dcu_cols, "timestamp") && has_column(dcu_cols, "value") &&
              has_column(dcu_cols, "quality");
    if (requested == APP_STREAM_SCHEMA_SNF) {
        if (!snf) return fail(reason, reason_size, "not_found");
        *out = APP_STREAM_SCHEMA_SNF;
        *table_out = "telemetry";
        return 0;
    }
    if (requested == APP_STREAM_SCHEMA_DCU || dcu) {
        if (!dcu && !dcu_legacy) return fail(reason, reason_size, "not_found");
        *out = APP_STREAM_SCHEMA_DCU;
        *table_out = dcu ? "dcu_telemetry_history" : "telemetry";
        return 0;
    }
    if (snf) {
        *out = APP_STREAM_SCHEMA_SNF;
        *table_out = "telemetry";
        return 0;
    }
    if (dcu_legacy) {
        *out = APP_STREAM_SCHEMA_DCU;
        *table_out = "telemetry";
        return 0;
    }
    return fail(reason, reason_size, "not_found");
}

static int build_pull_sql(sqlite3 *db, app_stream_schema_t schema, const char *table,
                          size_t allowed_count, int has_floor, char **sql_out, char *reason,
                          size_t reason_size) {
    sqlite3_str *sql = sqlite3_str_new(db);
    if (!sql) return fail(reason, reason_size, "internal");
    if (schema == APP_STREAM_SCHEMA_DCU) {
        sqlite3_str_appendf(sql,
                            "SELECT \"timestamp\", rowid, tag_id, value, quality FROM %s "
                            "WHERE tag_id IN (",
                            table);
    } else {
        sqlite3_str_appendall(
            sql, "SELECT wall_ts_us, tag_id, tag_id, val, q FROM telemetry "
                 "WHERE tag_id IN (");
    }
    for (size_t i = 0; i < allowed_count; i++) {
        if (i) sqlite3_str_appendall(sql, ",");
        sqlite3_str_appendall(sql, "?");
    }
    if (has_floor) {
        if (schema == APP_STREAM_SCHEMA_DCU) {
            sqlite3_str_appendall(
                sql, ") AND (\"timestamp\" > ? OR (\"timestamp\" = ? AND rowid > ?)) "
                     "ORDER BY \"timestamp\" ASC, rowid ASC LIMIT ?;");
        } else {
            sqlite3_str_appendall(
                sql, ") AND (wall_ts_us > ? OR (wall_ts_us = ? AND tag_id > ?)) "
                     "ORDER BY wall_ts_us ASC, tag_id ASC LIMIT ?;");
        }
    } else if (schema == APP_STREAM_SCHEMA_DCU) {
        sqlite3_str_appendall(sql, ") ORDER BY \"timestamp\" ASC, rowid ASC LIMIT ?;");
    } else {
        sqlite3_str_appendall(sql, ") ORDER BY wall_ts_us ASC, tag_id ASC LIMIT ?;");
    }
    if (sqlite3_str_errcode(sql) != SQLITE_OK) {
        sqlite3_free(sqlite3_str_finish(sql));
        return fail(reason, reason_size, "internal");
    }
    char *text = sqlite3_str_finish(sql);
    if (!text) return fail(reason, reason_size, "internal");
    *sql_out = text;
    return 0;
}

static uint64_t ts_to_ms(sqlite3_int64 ts, app_stream_schema_t schema) {
    if (ts <= 0) return 0;
    if (schema == APP_STREAM_SCHEMA_DCU) {
        uint64_t sec = (uint64_t)ts;
        if (sec > UINT64_MAX / 1000ULL) return UINT64_MAX;
        return sec * 1000ULL;
    }
    return (uint64_t)ts / 1000ULL;
}

static int persist_pull_rows(sqlite3 *db, const char *app_id, const stream_state_t *state,
                             const stream_meta_t *meta, size_t used, app_stream_schema_t schema,
                             app_stream_sqlite_row_t *out, char *reason, size_t reason_size) {
    sqlite3_int64 next = state->next_cursor > 0 ? state->next_cursor : 1;
    if (exec_sql(db, "BEGIN IMMEDIATE;") != 0) return fail(reason, reason_size, "internal");
    int ok = 1;
    for (size_t i = 0; i < used; i++) {
        sqlite3_int64 cursor = 0;
        int found = 0;
        if (lookup_cursor_by_pos(db, app_id, meta[i].ts, meta[i].tie_key, &cursor, &found) != 0) {
            ok = 0;
            break;
        }
        if (!found) {
            if (next >= INT64_MAX) {
                ok = 0;
                break;
            }
            cursor = next++;
            if (insert_cursor(db, app_id, cursor, meta[i].ts, meta[i].tie_key) != 0) {
                ok = 0;
                break;
            }
        }
        out[i].cursor = (uint64_t)cursor;
        out[i].ts_ms = ts_to_ms(meta[i].ts, schema);
        out[i].source_ts = out[i].ts_ms;
    }
    if (ok && next != state->next_cursor) {
        if (update_next_cursor(db, app_id, next) != 0) ok = 0;
    }
    if (!ok) {
        (void)exec_sql(db, "ROLLBACK;");
        return fail(reason, reason_size, "internal");
    }
    if (exec_sql(db, "COMMIT;") != 0) {
        (void)exec_sql(db, "ROLLBACK;");
        return fail(reason, reason_size, "internal");
    }
    return 0;
}

int app_stream_sqlite_pull(struct sqlite3 *db, app_stream_schema_t schema,
                           const uint32_t *allowed_handles, size_t allowed_count,
                           const char *app_id, uint64_t after_cursor, uint32_t limit,
                           app_stream_sqlite_row_t *out, size_t cap, size_t *count, char *reason,
                           size_t reason_size) {
    if (count) *count = 0;
    if (!db || !app_id || !app_id[0] || !out || !count || !allowed_handles || allowed_count == 0 ||
        limit == 0 || limit > 64 || cap == 0 || limit > cap) {
        return fail(reason, reason_size, "invalid");
    }
    app_stream_schema_t resolved = APP_STREAM_SCHEMA_AUTO;
    const char *table = "telemetry";
    if (detect_schema(db, schema, &resolved, &table, reason, reason_size) != 0) return -1;
    if (ensure_schema(db) != 0 || ensure_state(db, app_id) != 0) {
        return fail(reason, reason_size, "internal");
    }
    stream_state_t state;
    if (load_state(db, app_id, &state) != 0) return fail(reason, reason_size, "internal");

    uint64_t floor = after_cursor > (uint64_t)state.acked_cursor ? after_cursor
                                                                 : (uint64_t)state.acked_cursor;
    int has_floor = floor > 0;
    sqlite3_int64 floor_ts = 0;
    sqlite3_int64 floor_key = 0;
    if (has_floor) {
        if (floor == (uint64_t)state.acked_cursor && state.has_acked) {
            floor_ts = state.acked_ts;
            floor_key = state.acked_key;
        } else {
            sqlite3_int64 floor_sql = floor > (uint64_t)INT64_MAX ? INT64_MAX : (sqlite3_int64)floor;
            int found = 0;
            if (lookup_cursor_pos(db, app_id, floor_sql, &floor_ts, &floor_key, &found) != 0) {
                return fail(reason, reason_size, "internal");
            }
            if (!found) return fail(reason, reason_size, "invalid");
        }
    }

    char *sql = NULL;
    if (build_pull_sql(db, resolved, table, allowed_count, has_floor, &sql, reason,
                       reason_size) != 0) {
        return -1;
    }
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
    if (has_floor) {
        sqlite3_bind_int64(stmt, bind_index++, floor_ts);
        sqlite3_bind_int64(stmt, bind_index++, floor_ts);
        sqlite3_bind_int64(stmt, bind_index++, floor_key);
    }
    sqlite3_bind_int(stmt, bind_index, (int)limit);

    stream_meta_t *meta = calloc(limit, sizeof(*meta));
    if (!meta) {
        sqlite3_finalize(stmt);
        return fail(reason, reason_size, "internal");
    }
    size_t used = 0;
    int rc = SQLITE_DONE;
    while (used < cap) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            meta[used].ts = sqlite3_column_int64(stmt, 0);
            meta[used].tie_key = sqlite3_column_int64(stmt, 1);
            app_stream_sqlite_row_t *row = &out[used];
            memset(row, 0, sizeof(*row));
            row->handle = (uint32_t)sqlite3_column_int64(stmt, 2);
            row->value = sqlite3_column_double(stmt, 3);
            int q = sqlite3_column_int(stmt, 4);
            row->quality = q == 1 ? 1u : (q == 2 ? 2u : 0u);
            used++;
            continue;
        }
        if (rc == SQLITE_DONE) break;
        break;
    }
    if (used == cap && rc == SQLITE_ROW) {
        /* cap == limit (validated above); consume the LIMIT terminator or error. */
        int rc2 = sqlite3_step(stmt);
        rc = rc2 == SQLITE_DONE ? SQLITE_DONE : (rc2 == SQLITE_ROW ? SQLITE_ERROR : rc2);
    }
    int fin = sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE || fin != SQLITE_OK) {
        free(meta);
        return fail(reason, reason_size, "internal");
    }
    if (used == 0) {
        free(meta);
        return 0;
    }
    int persist = persist_pull_rows(db, app_id, &state, meta, used, resolved, out, reason,
                                    reason_size);
    free(meta);
    if (persist != 0) return -1;
    *count = used;
    return 0;
}

static int update_acked_state(sqlite3 *db, const char *app_id, sqlite3_int64 cursor,
                              sqlite3_int64 ts, sqlite3_int64 key) {
    if (exec_sql(db, "BEGIN IMMEDIATE;") != 0) return -1;
    sqlite3_stmt *stmt = NULL;
    int ok = 1;
    if (sqlite3_prepare_v2(db,
                           "UPDATE app_stream_state SET acked_cursor = ?, acked_ts = ?, "
                           "acked_key = ?, has_acked = 1 WHERE app_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        ok = 0;
    } else {
        sqlite3_bind_int64(stmt, 1, cursor);
        sqlite3_bind_int64(stmt, 2, ts);
        sqlite3_bind_int64(stmt, 3, key);
        sqlite3_bind_text(stmt, 4, app_id, -1, SQLITE_STATIC);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        int fin = sqlite3_finalize(stmt);
        if (fin != SQLITE_OK) ok = 0;
    }
    if (ok) {
        stmt = NULL;
        if (sqlite3_prepare_v2(db,
                               "DELETE FROM app_stream_cursor WHERE app_id = ? AND cursor <= ?;",
                               -1, &stmt, NULL) != SQLITE_OK) {
            ok = 0;
        } else {
            sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
            sqlite3_bind_int64(stmt, 2, cursor);
            ok = sqlite3_step(stmt) == SQLITE_DONE;
            int fin = sqlite3_finalize(stmt);
            if (fin != SQLITE_OK) ok = 0;
        }
    }
    if (!ok) {
        (void)exec_sql(db, "ROLLBACK;");
        return -1;
    }
    if (exec_sql(db, "COMMIT;") != 0) {
        (void)exec_sql(db, "ROLLBACK;");
        return -1;
    }
    return 0;
}

int app_stream_sqlite_ack(struct sqlite3 *db, const char *app_id, uint64_t cursor, char *reason,
                          size_t reason_size) {
    if (!db || !app_id || !app_id[0]) return fail(reason, reason_size, "invalid");
    if (ensure_schema(db) != 0 || ensure_state(db, app_id) != 0) {
        return fail(reason, reason_size, "internal");
    }
    stream_state_t state;
    if (load_state(db, app_id, &state) != 0) return fail(reason, reason_size, "internal");
    if (cursor == 0) return 0;
    sqlite3_int64 cursor_sql = cursor > (uint64_t)INT64_MAX ? INT64_MAX : (sqlite3_int64)cursor;
    if (cursor_sql <= state.acked_cursor) return 0;
    sqlite3_int64 ts = 0;
    sqlite3_int64 key = 0;
    int found = 0;
    if (lookup_cursor_pos(db, app_id, cursor_sql, &ts, &key, &found) != 0) {
        return fail(reason, reason_size, "internal");
    }
    if (!found) return 0;
    if (update_acked_state(db, app_id, cursor_sql, ts, key) != 0) {
        return fail(reason, reason_size, "internal");
    }
    return 0;
}

static int history_source_query(void *ctx, const char *app_id, const char *contract_version,
                                const char *point, uint64_t end_ts, size_t limit,
                                edge_history_row_t *out, size_t *count, char *next_cursor,
                                size_t cursor_cap) {
    (void)app_id;
    app_stream_history_source_t *src = (app_stream_history_source_t *)ctx;
    if (!src || !src->db || !contract_version || !count || (limit > 0 && !out)) return -1;
    *count = 0;
    long long key_ts = 0;
    unsigned long long key_seq = 0;
    int has_cursor = 0;
    if (next_cursor && next_cursor[0]) {
        if (sscanf(next_cursor, "%lld:%llu", &key_ts, &key_seq) != 2) return -1;
        has_cursor = 1;
    }
    if (next_cursor && cursor_cap) next_cursor[0] = '\0';
    if (limit == 0) return 0;
    app_stream_schema_t resolved = APP_STREAM_SCHEMA_AUTO;
    const char *table = "telemetry";
    {
        char why[64] = "";
        if (detect_schema(src->db, src->schema, &resolved, &table, why, sizeof(why)) != 0) {
            return -1;
        }
    }
    int snf_rowid = 0;
    if (resolved == APP_STREAM_SCHEMA_SNF) {
        sqlite3_stmt *probe = NULL;
        if (sqlite3_prepare_v2(src->db, "SELECT rowid FROM telemetry LIMIT 0", -1, &probe, NULL) ==
            SQLITE_OK) {
            snf_rowid = 1;
        }
        sqlite3_finalize(probe);
    }
    /* Only the DCU schema needs a formatted table name; building dcu_sql
     * unconditionally allocated on every SnF history query too. */
    char *dcu_sql = NULL;
    if (resolved == APP_STREAM_SCHEMA_DCU) {
        sqlite3_str *dcu_sql_str = sqlite3_str_new(src->db);
        if (!dcu_sql_str) return -1;
        sqlite3_str_appendf(dcu_sql_str,
                 "SELECT CASE WHEN \"timestamp\" <= 0 THEN 0 ELSE \"timestamp\" * 1000 END, "
                 "rowid, value, quality FROM %s WHERE tag_id = ?1 "
                 "AND (CASE WHEN \"timestamp\" <= 0 THEN 0 ELSE \"timestamp\" * 1000 END) <= ?2 "
                 "AND (?3 = 0 OR (CASE WHEN \"timestamp\" <= 0 THEN 0 ELSE \"timestamp\" * 1000 END) < ?4 "
                 "OR ((CASE WHEN \"timestamp\" <= 0 THEN 0 ELSE \"timestamp\" * 1000 END) = ?4 AND rowid < ?5)) "
                 "ORDER BY 1 DESC, rowid DESC LIMIT ?6;",
                 table);
        dcu_sql = sqlite3_str_finish(dcu_sql_str);
        if (!dcu_sql) return -1;
    }
    const char *sql =
        resolved == APP_STREAM_SCHEMA_DCU
            ? dcu_sql
            : snf_rowid
                  ? "SELECT CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END, rowid, "
                    "val, q FROM telemetry WHERE tag_id = ?1 "
                    "AND (CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END) <= ?2 "
                    "AND (?3 = 0 OR (CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END) < ?4 "
                    "OR ((CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END) = ?4 AND rowid < ?5)) "
                    "ORDER BY 1 DESC, rowid DESC LIMIT ?6;"
                  : "SELECT CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END, "
                    "wall_ts_us, val, q FROM telemetry WHERE tag_id = ?1 "
                    "AND (CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END) <= ?2 "
                    "AND (?3 = 0 OR (CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END) < ?4 "
                    "OR ((CASE WHEN wall_ts_us <= 0 THEN 0 ELSE wall_ts_us / 1000 END) = ?4 AND wall_ts_us < ?5)) "
                    "ORDER BY 1 DESC, wall_ts_us DESC LIMIT ?6;";
    sqlite3_stmt *stmt = NULL;
    int prepare_rc = sqlite3_prepare_v2(src->db, sql, -1, &stmt, NULL);
    sqlite3_free(dcu_sql);
    if (prepare_rc != SQLITE_OK) return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)src->handle);
    sqlite3_bind_int64(stmt, 2,
                       end_ts > (uint64_t)INT64_MAX ? INT64_MAX : (sqlite3_int64)end_ts);
    sqlite3_bind_int(stmt, 3, has_cursor ? 1 : 0);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)key_ts);
    sqlite3_bind_int64(stmt, 5,
                       key_seq > (unsigned long long)INT64_MAX
                           ? (sqlite3_int64)INT64_MAX
                           : (sqlite3_int64)key_seq);
    sqlite3_bind_int(stmt, 6, (int)(limit > 1000000 ? 1000001 : limit + 1));
    size_t found = 0;
    int step = SQLITE_DONE;
    while (found < limit) {
        step = sqlite3_step(stmt);
        if (step != SQLITE_ROW) break;
        edge_history_row_t *row = &out[found];
        memset(row, 0, sizeof(*row));
        if (point) snprintf(row->point, sizeof(row->point), "%s", point);
        row->source_ts = sqlite3_column_int64(stmt, 0);
        row->seq = (uint64_t)sqlite3_column_int64(stmt, 1);
        row->value = sqlite3_column_double(stmt, 2);
        int q = sqlite3_column_int(stmt, 3);
        row->quality = q == 1 ? 2u : (q == 2 ? 1u : 0u);
        snprintf(row->contract_version, sizeof(row->contract_version), "%s", contract_version);
        found++;
    }
    if (found == limit) step = sqlite3_step(stmt);
    int more = step == SQLITE_ROW;
    if (step != SQLITE_ROW && step != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        return -1;
    }
    sqlite3_finalize(stmt);
    *count = found;
    if (more && found > 0 && next_cursor && cursor_cap) {
        snprintf(next_cursor, cursor_cap, "%lld:%llu", (long long)out[found - 1].source_ts,
                 (unsigned long long)out[found - 1].seq);
    }
    return 0;
}

void app_stream_sqlite_history_source(app_stream_history_source_t *storage, struct sqlite3 *db,
                                      app_stream_schema_t schema, uint32_t handle,
                                      edge_history_source_t *out) {
    if (!out) return;
    if (storage) {
        storage->db = db;
        storage->schema = schema;
        storage->handle = handle;
    }
    out->ctx = storage;
    out->query = history_source_query;
}
