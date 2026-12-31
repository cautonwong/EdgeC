/**
 * @file snf_sqlite_adapter.c
 * @brief SnF store port backed by the product SQLite service.
 */

#include "snf_sqlite_adapter.h"
#include "edge_log.h"

#include <sqlite3.h>
#include <string.h>
#include <time.h>

static sqlite3 *_db_svc(void *ctx) {
    return (sqlite3 *)sqlite_svc_get_db_handle((sqlite_svc_t *)ctx);
}

static sqlite3 *_db_drv(void *ctx) {
    storage_driver_t *drv = (storage_driver_t *)ctx;
    if (!drv || !drv->ops || !drv->ops->get_native_handle) return NULL;
    return (sqlite3 *)drv->ops->get_native_handle(drv);
}

static int _ensure_schema_db(sqlite3 *db) {
    if (!db) return -1;

    bool has_synced = false;
    bool has_wall = false;
    sqlite3_stmt *check_stmt = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(telemetry);", -1, &check_stmt, NULL) ==
        SQLITE_OK) {
        while (sqlite3_step(check_stmt) == SQLITE_ROW) {
            const char *col_name = (const char *)sqlite3_column_text(check_stmt, 1);
            if (!col_name) continue;
            if (strcmp(col_name, "synced") == 0) has_synced = true;
            if (strcmp(col_name, "wall_ts_us") == 0) has_wall = true;
        }
        sqlite3_finalize(check_stmt);
    }

    /* v18 迁移重建了 telemetry；没有 wall_ts_us 说明库形不对，不能退回单调键。 */
    if (!has_wall) {
        LOG_ERROR(LOG_CAT_NB,
                  "SnF: telemetry has no wall_ts_us column (schema v18 not applied); "
                  "rebuild the database (no shipped data)");
        return -1;
    }

    if (!has_synced) {
        if (sqlite3_exec(db, "ALTER TABLE telemetry ADD COLUMN synced INT DEFAULT 0;", NULL, NULL,
                         NULL) != SQLITE_OK) {
            LOG_ERROR(LOG_CAT_NB, "SnF: Failed to ALTER TABLE telemetry: %s", sqlite3_errmsg(db));
            return -1;
        }
        LOG_INFO(LOG_CAT_NB, "SnF: Successfully added 'synced' column to telemetry table.");
    }

    if (sqlite3_exec(db,
                     "CREATE INDEX IF NOT EXISTS idx_telemetry_synced ON telemetry(synced) "
                     "WHERE synced = 0;",
                     NULL, NULL, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to create synced index: %s", sqlite3_errmsg(db));
        return -1;
    }

    /* ADR-0025: schema v24 迁移建 snf_quarantine + telemetry.fail_count；
     * 这里幂等兜底（迁移未跑到的旧库形状不至于让隔离端口直接失效）。 */
    bool has_fail_count = false;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(telemetry);", -1, &check_stmt, NULL) ==
        SQLITE_OK) {
        while (sqlite3_step(check_stmt) == SQLITE_ROW) {
            const char *col_name = (const char *)sqlite3_column_text(check_stmt, 1);
            if (col_name && strcmp(col_name, "fail_count") == 0) has_fail_count = true;
        }
        sqlite3_finalize(check_stmt);
    }
    if (!has_fail_count &&
        sqlite3_exec(db, "ALTER TABLE telemetry ADD COLUMN fail_count INT NOT NULL DEFAULT 0;",
                     NULL, NULL, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to add fail_count: %s", sqlite3_errmsg(db));
        return -1;
    }
    if (sqlite3_exec(db,
                     "CREATE TABLE IF NOT EXISTS snf_quarantine ("
                     "wall_ts_us INTEGER NOT NULL, tag_id INT NOT NULL, ts INT, val REAL, "
                     "q INT, fail_count INT NOT NULL DEFAULT 0, "
                     "err_code INT NOT NULL DEFAULT 0, err_detail TEXT, "
                     "quarantined_at_ms INT NOT NULL DEFAULT 0, "
                     "PRIMARY KEY(wall_ts_us, tag_id)) WITHOUT ROWID;",
                     NULL, NULL, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to create snf_quarantine: %s", sqlite3_errmsg(db));
        return -1;
    }
    return 0;
}

static int _count_unsynced_db(sqlite3 *db, int *out_count) {
    if (!out_count) return -1;
    if (!db) return -1;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM telemetry WHERE synced = 0;", -1, &stmt,
                           NULL) != SQLITE_OK) {
        return -1;
    }
    int rc = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_count = sqlite3_column_int(stmt, 0);
        rc = 0;
    }
    sqlite3_finalize(stmt);
    return rc;
}

static int _read_unsynced_db(sqlite3 *db, uint32_t limit, snf_record_t *out, uint32_t cap,
                          uint32_t *out_count) {
    if (!out || !out_count || !cap) return -1;
    if (!db) return -1;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT wall_ts_us, ts, tag_id, val, q FROM telemetry "
                           "WHERE synced = 0 ORDER BY wall_ts_us ASC, tag_id ASC LIMIT ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to prepare sync query: %s", sqlite3_errmsg(db));
        return -1;
    }
    sqlite3_bind_int(stmt, 1, (int)limit);

    uint32_t count = 0;
    while (count < cap && sqlite3_step(stmt) == SQLITE_ROW) {
        out[count].wall_ts_us = (uint64_t)sqlite3_column_int64(stmt, 0);
        out[count].ts = (uint64_t)sqlite3_column_int64(stmt, 1);
        out[count].tag_id = (uint32_t)sqlite3_column_int(stmt, 2);
        out[count].value = sqlite3_column_double(stmt, 3);
        out[count].quality = (uint16_t)sqlite3_column_int(stmt, 4);
        count++;
    }
    sqlite3_finalize(stmt);
    *out_count = count;
    return 0;
}

static int _mark_synced_db(sqlite3 *db, const snf_record_t *records, uint32_t count) {
    if (!records || !count) return 0;
    if (!db) return -1;

    sqlite3_stmt *upd = NULL;
    if (sqlite3_prepare_v2(db,
                           "UPDATE telemetry SET synced = 1 "
                           "WHERE wall_ts_us = ? AND tag_id = ?;",
                           -1, &upd, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to prepare confirm statement: %s", sqlite3_errmsg(db));
        return -1;
    }

    int confirmed = 0;
    for (uint32_t i = 0; i < count; i++) {
        sqlite3_bind_int64(upd, 1, (sqlite3_int64)records[i].wall_ts_us);
        sqlite3_bind_int(upd, 2, (int)records[i].tag_id);
        if (sqlite3_step(upd) == SQLITE_DONE) confirmed++;
        sqlite3_reset(upd);
    }
    sqlite3_finalize(upd);
    if (confirmed > 0) LOG_INFO(LOG_CAT_NB, "SnF: Confirmed %d record(s) delivered.", confirmed);
    return 0;
}

static int _insert_svc(void *ctx, const PipeMsg *msg, uint64_t wall_ts_us) {
    return sqlite_svc_insert_at((sqlite_svc_t *)ctx, msg, wall_ts_us);
}

static int _insert_drv(void *ctx, const PipeMsg *msg, uint64_t wall_ts_us) {
    storage_driver_t *drv = (storage_driver_t *)ctx;
    if (!drv || !drv->ops || !drv->ops->insert_at) return -1;
    return drv->ops->insert_at(drv, msg, wall_ts_us);
}

/* ---- ADR-0025 毒丸死信隔离端口 ---- */

static int _note_failure_db(sqlite3 *db, const snf_record_t *record, int err_code,
                         uint32_t *out_fail_count) {
    (void)err_code;
    if (!record || !out_fail_count) return -1;
    if (!db) return -1;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "UPDATE telemetry SET fail_count = fail_count + 1 "
                           "WHERE wall_ts_us = ? AND tag_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)record->wall_ts_us);
    sqlite3_bind_int(stmt, 2, (int)record->tag_id);
    int rc = sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1 ? 0 : -1;
    sqlite3_finalize(stmt);
    if (rc != 0) return -1;

    if (sqlite3_prepare_v2(db,
                           "SELECT fail_count FROM telemetry "
                           "WHERE wall_ts_us = ? AND tag_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)record->wall_ts_us);
    sqlite3_bind_int(stmt, 2, (int)record->tag_id);
    rc = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_fail_count = (uint32_t)sqlite3_column_int(stmt, 0);
        rc = 0;
    }
    sqlite3_finalize(stmt);
    return rc;
}

static int _quarantine_move_db(sqlite3 *db, const snf_record_t *record, uint32_t fail_count,
                            int err_code, const char *err_detail) {
    if (!record) return -1;
    if (!db) return -1;

    struct timespec now;
    int64_t quarantined_at_ms = 0;
    if (clock_gettime(CLOCK_REALTIME, &now) == 0)
        quarantined_at_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;

    if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) return -1;
    int rc = -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR REPLACE INTO snf_quarantine"
                           "(wall_ts_us, tag_id, ts, val, q, fail_count, err_code, "
                           "err_detail, quarantined_at_ms) "
                           "SELECT wall_ts_us, tag_id, ts, val, q, ?, ?, ?, ? "
                           "FROM telemetry WHERE wall_ts_us = ? AND tag_id = ?;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, (int)fail_count);
        sqlite3_bind_int(stmt, 2, err_code);
        sqlite3_bind_text(stmt, 3, err_detail ? err_detail : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 4, quarantined_at_ms);
        sqlite3_bind_int64(stmt, 5, (sqlite3_int64)record->wall_ts_us);
        sqlite3_bind_int(stmt, 6, (int)record->tag_id);
        if (sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1) rc = 0;
        sqlite3_finalize(stmt);
    }
    if (rc == 0) {
        rc = -1;
        if (sqlite3_prepare_v2(db, "DELETE FROM telemetry WHERE wall_ts_us = ? AND tag_id = ?;",
                               -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, (sqlite3_int64)record->wall_ts_us);
            sqlite3_bind_int(stmt, 2, (int)record->tag_id);
            if (sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1) rc = 0;
            sqlite3_finalize(stmt);
        }
    }
    if (sqlite3_exec(db, rc == 0 ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL) != SQLITE_OK)
        rc = -1;
    if (rc != 0)
        LOG_ERROR(LOG_CAT_NB, "SnF: quarantine move failed: %s", sqlite3_errmsg(db));
    return rc;
}

static int _quarantine_list_db(sqlite3 *db, snf_quarantine_record_t *out, uint32_t cap,
                            uint32_t *out_count) {
    if (!out || !out_count || !cap) return -1;
    if (!db) return -1;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT wall_ts_us, ts, tag_id, val, q, fail_count, err_code, "
                           "err_detail, quarantined_at_ms FROM snf_quarantine "
                           "ORDER BY quarantined_at_ms ASC, wall_ts_us ASC, tag_id ASC "
                           "LIMIT ?;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_int(stmt, 1, (int)cap);

    uint32_t count = 0;
    while (count < cap && sqlite3_step(stmt) == SQLITE_ROW) {
        snf_quarantine_record_t *r = &out[count];
        memset(r, 0, sizeof(*r));
        r->record.wall_ts_us = (uint64_t)sqlite3_column_int64(stmt, 0);
        r->record.ts = (uint64_t)sqlite3_column_int64(stmt, 1);
        r->record.tag_id = (uint32_t)sqlite3_column_int(stmt, 2);
        r->record.value = sqlite3_column_double(stmt, 3);
        r->record.quality = (uint16_t)sqlite3_column_int(stmt, 4);
        r->fail_count = (uint32_t)sqlite3_column_int(stmt, 5);
        r->err_code = sqlite3_column_int(stmt, 6);
        const char *detail = (const char *)sqlite3_column_text(stmt, 7);
        if (detail) {
            strncpy(r->err_detail, detail, sizeof(r->err_detail) - 1);
        }
        r->quarantined_at_ms = (uint64_t)sqlite3_column_int64(stmt, 8);
        count++;
    }
    sqlite3_finalize(stmt);
    *out_count = count;
    return 0;
}

static int _quarantine_retry_db(sqlite3 *db, uint64_t wall_ts_us, uint32_t tag_id) {
    if (!db) return -1;
    if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) return -1;

    int rc = -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR REPLACE INTO telemetry"
                           "(wall_ts_us, tag_id, ts, val, q, synced, fail_count) "
                           "SELECT wall_ts_us, tag_id, ts, val, q, 0, 0 "
                           "FROM snf_quarantine WHERE wall_ts_us = ? AND tag_id = ?;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)wall_ts_us);
        sqlite3_bind_int(stmt, 2, (int)tag_id);
        if (sqlite3_step(stmt) == SQLITE_DONE)
            rc = sqlite3_changes(db) == 1 ? 0 : 1;
        sqlite3_finalize(stmt);
    }
    if (rc == 0) {
        rc = -1;
        if (sqlite3_prepare_v2(db,
                               "DELETE FROM snf_quarantine "
                               "WHERE wall_ts_us = ? AND tag_id = ?;",
                               -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, (sqlite3_int64)wall_ts_us);
            sqlite3_bind_int(stmt, 2, (int)tag_id);
            if (sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1) rc = 0;
            sqlite3_finalize(stmt);
        }
    }
    if (sqlite3_exec(db, rc == 0 ? "COMMIT;" : "ROLLBACK;", NULL, NULL, NULL) != SQLITE_OK)
        rc = -1;
    return rc;
}

static int _quarantine_purge_db(sqlite3 *db, uint64_t wall_ts_us, uint32_t tag_id) {
    if (!db) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "DELETE FROM snf_quarantine WHERE wall_ts_us = ? AND tag_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)wall_ts_us);
    sqlite3_bind_int(stmt, 2, (int)tag_id);
    int rc = -1;
    if (sqlite3_step(stmt) == SQLITE_DONE) rc = sqlite3_changes(db) == 1 ? 0 : 1;
    sqlite3_finalize(stmt);
    return rc;
}

/* --- Thin vtable wrappers: legacy sqlite_svc_t and storage_ops_t driver --- */

static int _svc_ensure_schema(void *ctx) { return _ensure_schema_db(_db_svc(ctx)); }
static int _drv_ensure_schema(void *ctx) { return _ensure_schema_db(_db_drv(ctx)); }
static int _svc_count_unsynced(void *ctx, int *out) { return _count_unsynced_db(_db_svc(ctx), out); }
static int _drv_count_unsynced(void *ctx, int *out) { return _count_unsynced_db(_db_drv(ctx), out); }
static int _svc_read_unsynced(void *ctx, uint32_t limit, snf_record_t *out, uint32_t cap,
                              uint32_t *out_count) {
    return _read_unsynced_db(_db_svc(ctx), limit, out, cap, out_count);
}
static int _drv_read_unsynced(void *ctx, uint32_t limit, snf_record_t *out, uint32_t cap,
                              uint32_t *out_count) {
    return _read_unsynced_db(_db_drv(ctx), limit, out, cap, out_count);
}
static int _svc_mark_synced(void *ctx, const snf_record_t *records, uint32_t count) {
    return _mark_synced_db(_db_svc(ctx), records, count);
}
static int _drv_mark_synced(void *ctx, const snf_record_t *records, uint32_t count) {
    return _mark_synced_db(_db_drv(ctx), records, count);
}
static int _svc_note_failure(void *ctx, const snf_record_t *r, int err_code, uint32_t *out) {
    return _note_failure_db(_db_svc(ctx), r, err_code, out);
}
static int _drv_note_failure(void *ctx, const snf_record_t *r, int err_code, uint32_t *out) {
    return _note_failure_db(_db_drv(ctx), r, err_code, out);
}
static int _svc_quarantine_move(void *ctx, const snf_record_t *r, uint32_t fail_count,
                                int err_code, const char *detail) {
    return _quarantine_move_db(_db_svc(ctx), r, fail_count, err_code, detail);
}
static int _drv_quarantine_move(void *ctx, const snf_record_t *r, uint32_t fail_count,
                                int err_code, const char *detail) {
    return _quarantine_move_db(_db_drv(ctx), r, fail_count, err_code, detail);
}
static int _svc_quarantine_list(void *ctx, snf_quarantine_record_t *out, uint32_t cap,
                                uint32_t *out_count) {
    return _quarantine_list_db(_db_svc(ctx), out, cap, out_count);
}
static int _drv_quarantine_list(void *ctx, snf_quarantine_record_t *out, uint32_t cap,
                                uint32_t *out_count) {
    return _quarantine_list_db(_db_drv(ctx), out, cap, out_count);
}
static int _svc_quarantine_retry(void *ctx, uint64_t wall_ts_us, uint32_t tag_id) {
    return _quarantine_retry_db(_db_svc(ctx), wall_ts_us, tag_id);
}
static int _drv_quarantine_retry(void *ctx, uint64_t wall_ts_us, uint32_t tag_id) {
    return _quarantine_retry_db(_db_drv(ctx), wall_ts_us, tag_id);
}
static int _svc_quarantine_purge(void *ctx, uint64_t wall_ts_us, uint32_t tag_id) {
    return _quarantine_purge_db(_db_svc(ctx), wall_ts_us, tag_id);
}
static int _drv_quarantine_purge(void *ctx, uint64_t wall_ts_us, uint32_t tag_id) {
    return _quarantine_purge_db(_db_drv(ctx), wall_ts_us, tag_id);
}

snf_store_port_t snf_sqlite_store_port(sqlite_svc_t *db) {
    snf_store_port_t port = {
        .ctx = db,
        .ensure_schema = _svc_ensure_schema,
        .count_unsynced = _svc_count_unsynced,
        .read_unsynced = _svc_read_unsynced,
        .mark_synced = _svc_mark_synced,
        .insert = _insert_svc,
        .note_failure = _svc_note_failure,
        .quarantine_move = _svc_quarantine_move,
        .quarantine_list = _svc_quarantine_list,
        .quarantine_retry = _svc_quarantine_retry,
        .quarantine_purge = _svc_quarantine_purge,
    };
    return port;
}

snf_store_port_t snf_sqlite_store_port_driver(storage_driver_t *drv) {
    snf_store_port_t port = {
        .ctx = drv,
        .ensure_schema = _drv_ensure_schema,
        .count_unsynced = _drv_count_unsynced,
        .read_unsynced = _drv_read_unsynced,
        .mark_synced = _drv_mark_synced,
        .insert = _insert_drv,
        .note_failure = _drv_note_failure,
        .quarantine_move = _drv_quarantine_move,
        .quarantine_list = _drv_quarantine_list,
        .quarantine_retry = _drv_quarantine_retry,
        .quarantine_purge = _drv_quarantine_purge,
    };
    return port;
}
