#include "dcu_storage.h"

#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "edge_log.h"

#define GC_RETENTION_CHUNKS_PER_TICK 16
#define GC_QUOTA_ROUNDS_PER_TICK 64

/* Heap-allocated so dcu_storage_destroy() can detach an in-flight worker:
 * the worker only touches this job (never storage), checks cancel per chunk,
 * and the loop's after callback frees it even when storage is already gone. */
struct dcu_gc_job {
    uv_work_t req;
    dcu_storage_t* storage;
    atomic_bool cancel;
    atomic_bool detached;
    char* db_path;
    uint32_t retention_days;
    uint32_t quota_mb;
    int result;
};

/**
 * @brief 定时批量事务合并刷写回调 (libuv timer 驱动)
 */
static int _dcu_storage_flush_locked(dcu_storage_t* storage);

static void _flush_timer_cb(uv_timer_t* timer) {
    dcu_storage_t* storage = (dcu_storage_t*)timer->data;
    if (storage) {
        dcu_storage_flush(storage);
    }
}

/* Setting the pragma on an existing DB changes nothing without a one-time
 * VACUUM; without this, GC deletes rows but never reclaims the file. */
static void _ensure_auto_vacuum(sqlite3* db) {
    if (sqlite3_exec(db, "PRAGMA auto_vacuum = INCREMENTAL;", NULL, NULL, NULL) != SQLITE_OK) {
        LOG_WARN(LOG_CAT_SCHED, "DCU storage: cannot set auto_vacuum: %s", sqlite3_errmsg(db));
        return;
    }
    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA auto_vacuum;", -1, &stmt, NULL) != SQLITE_OK) return;
    int mode = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : -1;
    sqlite3_finalize(stmt);
    if (mode == 2) return;
    if (sqlite3_exec(db, "VACUUM;", NULL, NULL, NULL) == SQLITE_OK) {
        LOG_INFO(LOG_CAT_SCHED, "DCU storage: enabled incremental auto_vacuum (one-time VACUUM)");
    } else {
        LOG_WARN(LOG_CAT_SCHED, "DCU storage: auto_vacuum VACUUM failed: %s",
                 sqlite3_errmsg(db));
    }
}

static uint64_t _file_bytes(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
}

/* Quota is DB + WAL: an hourly checkpoint that never happens must not hide a
 * full data partition. */
static uint64_t _db_total_bytes(const char* db_path) {
    size_t len = strlen(db_path);
    char* wal = malloc(len + 5);
    if (!wal) return _file_bytes(db_path);
    snprintf(wal, len + 5, "%s-wal", db_path);
    uint64_t total = _file_bytes(db_path) + _file_bytes(wal);
    free(wal);
    return total;
}

static int _delete_oldest_telemetry(sqlite3* db, int limit) {
    if (!db || limit <= 0) return -1;
    sqlite3_stmt* count_stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM dcu_telemetry_history;", -1, &count_stmt,
                           NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_int64 rows = 0;
    if (sqlite3_step(count_stmt) == SQLITE_ROW) rows = sqlite3_column_int64(count_stmt, 0);
    sqlite3_finalize(count_stmt);
    if (rows <= 1) return 0; /* the last row is the surviving history shard */
    if ((sqlite3_int64)limit > rows - 1) limit = (int)(rows - 1);

    sqlite3_stmt* stmt = NULL;
    const char* sql = "DELETE FROM dcu_telemetry_history WHERE rowid IN "
                      "(SELECT rowid FROM dcu_telemetry_history ORDER BY timestamp ASC LIMIT ?);";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_int(stmt, 1, limit);
    int rc = sqlite3_step(stmt);
    int changed = sqlite3_changes(db);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? changed : -1;
}

static int _delete_expired_chunk(sqlite3* db, sqlite3_int64 cutoff, int limit) {
    if (!db || limit <= 0) return -1;
    sqlite3_stmt* stmt = NULL;
    const char* sql = "DELETE FROM dcu_telemetry_history WHERE rowid IN "
                      "(SELECT rowid FROM dcu_telemetry_history WHERE timestamp < ? "
                      "ORDER BY timestamp ASC "
                      "LIMIT ?);";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_int64(stmt, 1, cutoff);
    sqlite3_bind_int(stmt, 2, limit);
    int rc = sqlite3_step(stmt);
    int changed = sqlite3_changes(db);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? changed : -1;
}

/* Runs on either the loop thread (sync API) or the worker's private connection.
 * Never take the exclusive VACUUM lock on a live DB: bounded DELETE chunks,
 * PASSIVE WAL checkpoints and bounded incremental_vacuum reclaim pages. */
static int _gc_cancelled(const atomic_bool* cancel) {
    return cancel && atomic_load(cancel);
}

static int _gc_on_connection(sqlite3* db, const char* db_path, uint32_t retention_days,
                             uint32_t quota_mb, const atomic_bool* cancel) {
    if (!db) return -1;
    if (retention_days == 0 && (quota_mb == 0 || !db_path || !db_path[0])) return 0;
    if (_gc_cancelled(cancel)) return -2;
    (void)sqlite3_exec(db, "PRAGMA wal_checkpoint(PASSIVE);", NULL, NULL, NULL);
    int cleaned = 0;

    if (retention_days > 0) {
        sqlite3_int64 cutoff =
            (sqlite3_int64)time(NULL) - (sqlite3_int64)retention_days * 86400;
        int removed_total = 0;
        for (int chunk = 0; chunk < GC_RETENTION_CHUNKS_PER_TICK; chunk++) {
            if (_gc_cancelled(cancel)) return -2;
            int changed = _delete_expired_chunk(db, cutoff, 1000);
            if (changed < 0) return -1;
            if (changed == 0) break;
            removed_total += changed;
        }
        if (removed_total > 0) {
            cleaned = 1;
            LOG_INFO(LOG_CAT_SCHED, "DCU storage GC: retention removed %d row(s)", removed_total);
        }
    }

    if (quota_mb > 0 && db_path && db_path[0]) {
        uint64_t limit = (uint64_t)quota_mb * 1024ULL * 1024ULL;
        uint64_t last_total = 0;
        int stagnant = 0;
        for (int round = 0; round < GC_QUOTA_ROUNDS_PER_TICK; round++) {
            if (_gc_cancelled(cancel)) return -2;
            (void)sqlite3_exec(db, "PRAGMA wal_checkpoint(PASSIVE);", NULL, NULL, NULL);
            uint64_t total = _db_total_bytes(db_path);
            if (total <= limit) break;
            if (last_total != 0 && total >= last_total) {
                if (++stagnant >= 2) {
                    LOG_WARN(LOG_CAT_SCHED,
                             "DCU storage GC: quota unreclaimable at %llu bytes; keep remaining history",
                             (unsigned long long)total);
                    break;
                }
            } else {
                stagnant = 0;
            }
            last_total = total;
            int deleted = _delete_oldest_telemetry(db, 1000);
            if (deleted < 0) return -1;
            if (deleted == 0) break; /* table empty: nothing more this GC may remove */
            cleaned = 1;
            (void)sqlite3_exec(db, "PRAGMA wal_checkpoint(PASSIVE);", NULL, NULL, NULL);
            if (_gc_cancelled(cancel)) return -2;
            if (sqlite3_exec(db, "PRAGMA incremental_vacuum(256);", NULL, NULL, NULL) !=
                SQLITE_OK) {
                LOG_WARN(LOG_CAT_SCHED, "DCU storage GC: incremental_vacuum failed: %s",
                         sqlite3_errmsg(db));
                break;
            }
            /* Release the WAL file's preallocated pages after reclaiming; this is
             * not a full VACUUM and runs on the GC connection/worker thread. */
            if (_gc_cancelled(cancel)) return -2;
            (void)sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", NULL, NULL, NULL);
        }
    }
    return cleaned;
}

int dcu_storage_gc(dcu_storage_t* storage) {
    if (!storage || !storage->db || !storage->db_path) return -1;
    if (storage->gc_in_flight) return 0;
    (void)dcu_storage_flush(storage);
    uv_mutex_lock(&storage->lock);
    uint32_t retention_days = storage->retention_days;
    uint32_t quota_mb = storage->quota_mb;
    uv_mutex_unlock(&storage->lock);
    uv_mutex_lock(&storage->gc_lock);
    int cleaned = _gc_on_connection(storage->db, storage->db_path, retention_days, quota_mb, NULL);
    uv_mutex_unlock(&storage->gc_lock);
    return cleaned;
}

static void _gc_worker(uv_work_t* req) {
    dcu_gc_job_t* job = (dcu_gc_job_t*)req->data;
    if (!job) return;
    if (atomic_load(&job->cancel)) return;
    int result = 0;
    if (job->db_path && job->db_path[0]) {
        sqlite3* db = NULL;
        if (sqlite3_open_v2(job->db_path, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
            LOG_ERROR(LOG_CAT_SCHED, "DCU storage GC: worker open failed: %s",
                      db ? sqlite3_errmsg(db) : "out of memory");
            if (db) sqlite3_close(db);
            result = -1;
        } else {
            sqlite3_busy_timeout(db, 5000);
            result = _gc_on_connection(db, job->db_path, job->retention_days, job->quota_mb,
                                       &job->cancel);
            sqlite3_close(db);
        }
    }
    job->result = result;
}

static void _gc_after(uv_work_t* req, int status) {
    dcu_gc_job_t* job = (dcu_gc_job_t*)req->data;
    if (!job) return;
    if (atomic_load(&job->detached)) {
        free(job->db_path);
        free(job);
        return;
    }
    dcu_storage_t* storage = job->storage;
    if (status != 0 && job->result == 0) job->result = -1;
    if (storage && job->result < 0) {
        LOG_WARN(LOG_CAT_SCHED, "DCU storage GC: async worker failed (status=%d)", status);
    }
    if (storage) {
        storage->gc_job = NULL;
        storage->gc_in_flight = false;
    }
    free(job->db_path);
    free(job);
}

int dcu_storage_gc_async(dcu_storage_t* storage) {
    if (!storage || !storage->loop || !storage->db || !storage->db_path ||
        !storage->db_path[0]) {
        return -1;
    }
    if (strcmp(storage->db_path, ":memory:") == 0) return 0;
    uv_mutex_lock(&storage->lock);
    uint32_t retention_days = storage->retention_days;
    uint32_t quota_mb = storage->quota_mb;
    uv_mutex_unlock(&storage->lock);
    if (retention_days == 0 && quota_mb == 0) return 0;
    if (storage->gc_in_flight) return 0;

    dcu_gc_job_t* job = calloc(1, sizeof(*job));
    if (!job) return -1;
    size_t path_len = strlen(storage->db_path);
    job->db_path = malloc(path_len + 1);
    if (!job->db_path) {
        free(job);
        return -1;
    }
    memcpy(job->db_path, storage->db_path, path_len + 1);
    job->storage = storage;
    job->retention_days = retention_days;
    job->quota_mb = quota_mb;
    atomic_init(&job->cancel, false);
    atomic_init(&job->detached, false);
    job->req.data = job;
    storage->gc_job = job;
    storage->gc_in_flight = true;
    int rc = uv_queue_work(storage->loop, &job->req, _gc_worker, _gc_after);
    if (rc != 0) {
        storage->gc_job = NULL;
        storage->gc_in_flight = false;
        free(job->db_path);
        free(job);
        LOG_WARN(LOG_CAT_SCHED, "DCU storage GC: uv_queue_work failed: %s", uv_strerror(rc));
        return -1;
    }
    return 1;
}

static void _gc_timer_cb(uv_timer_t* timer) {
    dcu_storage_t* storage = (dcu_storage_t*)timer->data;
    if (storage) (void)dcu_storage_gc_async(storage);
}

void dcu_storage_set_retention(dcu_storage_t* storage, uint32_t retention_days,
                               uint32_t quota_mb) {
    if (!storage) return;
    uv_mutex_lock(&storage->lock);
    storage->retention_days = retention_days;
    storage->quota_mb = quota_mb;
    uv_mutex_unlock(&storage->lock);
}

/**
 * @brief 初始化 SQLite 数据库与事务合并存储服务
 *
 * 所有权约定：storage 只由创建它的 uv 循环线程使用（cmd/dcu 不创建线程）。
 * 异步 GC 在独立堆作业与私有 SQLite 连接上运行，只读取作业内配置副本；
 * 在途期间由 gc_in_flight 阻止重叠回收，destroy 可脱离作业而不触碰 storage。
 * SQLite 内部互斥量在 open/close 上顺序相反，TSAN 会报 lock-order-inversion；
 * 属第三方库内部顺序，见 ci/tsan.supp。
 */
int dcu_storage_init(dcu_storage_t* storage, uv_loop_t* loop, const char* db_path) {
    if (!storage || !loop || !db_path) return -1;

    storage->loop = loop;
    storage->cache_count = 0;
    memset(storage->cache, 0, sizeof(storage->cache));
    storage->gc_timer_active = false;
    storage->retention_days = 30;
    storage->quota_mb = 1024;
    storage->gc_job = NULL;
    storage->gc_in_flight = false;
    storage->db_path = NULL;
    uv_mutex_init(&storage->lock);
    uv_mutex_init(&storage->gc_lock);

    // 1. 直接打开 SQLite
    int ret = sqlite3_open(db_path, &storage->db);
    if (ret != SQLITE_OK) {
        if (storage->db) {
            sqlite3_close(storage->db);
            storage->db = NULL;
        }
        uv_mutex_destroy(&storage->gc_lock);
        uv_mutex_destroy(&storage->lock);
        return -3;
    }
    size_t path_len = strlen(db_path);
    storage->db_path = malloc(path_len + 1);
    if (!storage->db_path) {
        sqlite3_close(storage->db);
        storage->db = NULL;
        uv_mutex_destroy(&storage->gc_lock);
        uv_mutex_destroy(&storage->lock);
        return -4;
    }
    memcpy(storage->db_path, db_path, path_len + 1);

    // 开启 5 秒繁忙重试窗口
    sqlite3_busy_timeout(storage->db, 5000);

    // 3. auto_vacuum 必须先于 WAL 与建表；已有库由一次性 VACUUM 生效
    _ensure_auto_vacuum(storage->db);
    sqlite3_exec(storage->db, "PRAGMA journal_mode = WAL;", NULL, NULL, NULL);
    sqlite3_exec(storage->db, "PRAGMA synchronous = NORMAL;", NULL, NULL, NULL);

    // 4. 原子化建表。历史表叫 dcu_telemetry_history，不叫 telemetry：
    // 同一 DB 文件里 telemetry 归 sqlite_service 的 SnF 迁移所有（v18
    // DROP 重建为 wall_ts_us 键），同名会让 DCU flush 整批回滚、
    // dcu_telemetry_latest 永远落不了库。
    const char* sql_init =
        "CREATE TABLE IF NOT EXISTS dcu_meters (meter_address TEXT PRIMARY KEY, protocol_type "
        "TEXT, channel_id INTEGER);"
        "CREATE TABLE IF NOT EXISTS dcu_telemetry_latest (meter_address TEXT, oad INTEGER, value "
        "REAL, updated_at INTEGER, PRIMARY KEY (meter_address, oad));"
        "CREATE TABLE IF NOT EXISTS dcu_freeze_history (meter_address TEXT, freeze_oad INTEGER, "
        "freeze_time INTEGER, source_oad INTEGER, frozen_value REAL, PRIMARY KEY (meter_address, "
        "freeze_oad, freeze_time, source_oad));"
        "CREATE TABLE IF NOT EXISTS dcu_telemetry_history (timestamp INTEGER, tag_id INTEGER, "
        "value REAL, "
        "device_id INTEGER, quality INTEGER);"
        "CREATE TABLE IF NOT EXISTS event_history (meter_address TEXT, oi INTEGER, start_time "
        "INTEGER, end_time INTEGER, snapshot_value REAL, PRIMARY KEY (meter_address, oi, "
        "start_time));"
        "CREATE TABLE IF NOT EXISTS dcu_params (oi INTEGER NOT NULL, attr INTEGER NOT NULL, "
        "value BLOB NOT NULL, updated_at INTEGER NOT NULL, PRIMARY KEY (oi, attr));"
        "CREATE TABLE IF NOT EXISTS dcu_param_audit (id INTEGER PRIMARY KEY AUTOINCREMENT, "
        "oi INTEGER NOT NULL, attr INTEGER NOT NULL, changed_at INTEGER NOT NULL, "
        "source TEXT NOT NULL, old_value BLOB, new_value BLOB);";

    sqlite3_exec(storage->db, sql_init, NULL, NULL, NULL);

    // 创建高性能索引
    sqlite3_exec(storage->db,
                 "CREATE INDEX IF NOT EXISTS idx_freeze_query ON dcu_freeze_history "
                 "(meter_address, freeze_oad, freeze_time);",
                 NULL, NULL, NULL);
    sqlite3_exec(storage->db,
                 "CREATE INDEX IF NOT EXISTS idx_dcu_telemetry_history_ts ON "
                 "dcu_telemetry_history(timestamp);",
                 NULL, NULL,
                 NULL);

    // 6. 初始化并挂接闲时 10 秒合并落盘定时器 (libuv)
    uv_timer_init(loop, &storage->flush_timer);
    storage->flush_timer.data = storage;
    uv_timer_start(&storage->flush_timer, _flush_timer_cb, 10000, 10000);
    storage->timer_active = true;

    uv_timer_init(loop, &storage->gc_timer);
    storage->gc_timer.data = storage;
    uv_timer_start(&storage->gc_timer, _gc_timer_cb, 60000, 60000);
    storage->gc_timer_active = true;

    // [Optimization] 预编译冻结语句
    const char* freeze_sql =
        "INSERT OR REPLACE INTO dcu_freeze_history (meter_address, freeze_oad, freeze_time, "
        "source_oad, frozen_value) VALUES (?, ?, ?, ?, ?);";
    sqlite3_prepare_v2(storage->db, freeze_sql, -1, &storage->stmt_freeze, NULL);

    const char* trim_sql =
        "DELETE FROM dcu_freeze_history WHERE meter_address = ? AND freeze_oad = ? "
        "AND source_oad = ? AND freeze_time NOT IN (SELECT freeze_time FROM dcu_freeze_history "
        "WHERE meter_address = ? AND freeze_oad = ? AND source_oad = ? "
        "ORDER BY freeze_time DESC LIMIT ?);";
    sqlite3_prepare_v2(storage->db, trim_sql, -1, &storage->stmt_trim_freeze, NULL);

    return 0;
}

int dcu_storage_write_telemetry(dcu_storage_t* storage, const char* addr, uint32_t device_id,
                                uint32_t oad, double value) {
    if (!storage || !addr) return -1;

    int rc = 0;
    uv_mutex_lock(&storage->lock);
    if (storage->cache_count >= STORAGE_CACHE_MAX) {
        rc = _dcu_storage_flush_locked(storage);
        if (rc != 0) {
            uv_mutex_unlock(&storage->lock);
            return rc;
        }
    }

    if (storage->cache_count < STORAGE_CACHE_MAX) {
        telemetry_cache_entry_t* entry = &storage->cache[storage->cache_count];
        strncpy(entry->meter_address, addr, STORAGE_ADDR_LEN - 1);
        entry->meter_address[STORAGE_ADDR_LEN - 1] = '\0';
        entry->oad = oad;
        entry->value = value;
        entry->ts = (uint64_t)time(NULL);
        entry->device_id = device_id;

        storage->cache_count++;
    }

    if (storage->cache_count >= STORAGE_CACHE_MAX) {
        rc = _dcu_storage_flush_locked(storage);
    }
    uv_mutex_unlock(&storage->lock);

    return rc;
}

int dcu_storage_write_freeze(dcu_storage_t* storage, const char* addr, uint32_t freeze_oad,
                             uint64_t freeze_time, uint32_t src_oad, double value) {
    if (!storage || !addr || !storage->stmt_freeze) return -1;
    sqlite3_stmt* stmt = storage->stmt_freeze;
    sqlite3_bind_text(stmt, 1, addr, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)freeze_oad);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)freeze_time);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)src_oad);
    sqlite3_bind_double(stmt, 5, value);
    int ret = sqlite3_step(stmt);
    sqlite3_reset(stmt);
    return (ret == SQLITE_DONE) ? 0 : -3;
}

int dcu_storage_trim_freeze(dcu_storage_t* storage, const char* addr, uint32_t freeze_oad,
                            uint32_t src_oad, uint32_t keep) {
    if (!storage || !storage->db || !addr || keep == 0) return -1;
    sqlite3_stmt* stmt = storage->stmt_trim_freeze;
    if (!stmt) return -2;
    sqlite3_bind_text(stmt, 1, addr, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)freeze_oad);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)src_oad);
    sqlite3_bind_text(stmt, 4, addr, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 5, (sqlite3_int64)freeze_oad);
    sqlite3_bind_int64(stmt, 6, (sqlite3_int64)src_oad);
    sqlite3_bind_int64(stmt, 7, (sqlite3_int64)keep);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -3;
    sqlite3_reset(stmt);
    return rc;
}

int dcu_storage_write_event(dcu_storage_t* storage, const char* addr, uint16_t oi,
                            uint64_t start_time, uint64_t end_time, float snapshot_val) {
    if (!storage || !addr) return -1;
    sqlite3_stmt* stmt;
    const char* sql =
        "INSERT OR REPLACE INTO event_history (meter_address, oi, start_time, end_time, "
        "snapshot_value) VALUES (?, ?, ?, ?, ?);";
    if (sqlite3_prepare_v2(storage->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -2;
    sqlite3_bind_text(stmt, 1, addr, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, oi);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)start_time);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)end_time);
    sqlite3_bind_double(stmt, 5, (double)snapshot_val);
    int ret = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (ret == SQLITE_DONE) ? 0 : -3;
}

static int _dcu_storage_flush_locked(dcu_storage_t* storage) {
    if (!storage || !storage->db || storage->cache_count == 0) return 0;

    if (sqlite3_exec(storage->db, "BEGIN IMMEDIATE TRANSACTION;", NULL, NULL, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_SCHED, "DCU storage flush: BEGIN failed: %s",
                  sqlite3_errmsg(storage->db));
        return -1;
    }
    const char* upsert_sql =
        "INSERT OR REPLACE INTO dcu_telemetry_latest (meter_address, oad, value, updated_at) "
        "VALUES (?, ?, ?, ?);";
    const char* hist_sql =
        "INSERT INTO dcu_telemetry_history (timestamp, tag_id, value, device_id, quality) "
        "VALUES (?, ?, ?, ?, "
        "?);";
    sqlite3_stmt *stmt_up = NULL, *stmt_hist = NULL;
    int rc = 0;
    if (sqlite3_prepare_v2(storage->db, upsert_sql, -1, &stmt_up, NULL) != SQLITE_OK) {
        rc = -2;
        goto rollback;
    }
    if (sqlite3_prepare_v2(storage->db, hist_sql, -1, &stmt_hist, NULL) != SQLITE_OK) {
        rc = -3;
        goto rollback;
    }
    for (uint16_t i = 0; i < storage->cache_count; i++) {
        telemetry_cache_entry_t* entry = &storage->cache[i];
        sqlite3_bind_text(stmt_up, 1, entry->meter_address, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt_up, 2, (sqlite3_int64)entry->oad);
        sqlite3_bind_double(stmt_up, 3, entry->value);
        sqlite3_bind_int64(stmt_up, 4, (sqlite3_int64)entry->ts);
        if (sqlite3_step(stmt_up) != SQLITE_DONE) {
            LOG_ERROR(LOG_CAT_SCHED, "DCU storage flush: latest insert failed: %s",
                      sqlite3_errmsg(storage->db));
            rc = -4;
            goto rollback;
        }
        sqlite3_reset(stmt_up);
        sqlite3_bind_int64(stmt_hist, 1, (sqlite3_int64)entry->ts);
        sqlite3_bind_int64(stmt_hist, 2, (sqlite3_int64)entry->oad);
        sqlite3_bind_double(stmt_hist, 3, entry->value);
        sqlite3_bind_int64(stmt_hist, 4, (sqlite3_int64)entry->device_id);
        sqlite3_bind_int(stmt_hist, 5, 0);
        if (sqlite3_step(stmt_hist) != SQLITE_DONE) {
            LOG_ERROR(LOG_CAT_SCHED, "DCU storage flush: history insert failed: %s",
                      sqlite3_errmsg(storage->db));
            rc = -5;
            goto rollback;
        }
        sqlite3_reset(stmt_hist);
    }
    if (sqlite3_finalize(stmt_up) != SQLITE_OK) {
        stmt_up = NULL;
        rc = -4;
        goto rollback;
    }
    stmt_up = NULL;
    if (sqlite3_finalize(stmt_hist) != SQLITE_OK) {
        stmt_hist = NULL;
        rc = -5;
        goto rollback;
    }
    stmt_hist = NULL;
    if (sqlite3_exec(storage->db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_SCHED, "DCU storage flush: COMMIT failed: %s",
                  sqlite3_errmsg(storage->db));
        rc = -6;
        goto rollback;
    }
    storage->cache_count = 0;
    return 0;

rollback:
    if (stmt_up) sqlite3_finalize(stmt_up);
    if (stmt_hist) sqlite3_finalize(stmt_hist);
    sqlite3_exec(storage->db, "ROLLBACK;", NULL, NULL, NULL);
    return rc;
}

int dcu_storage_flush(dcu_storage_t* storage) {
    if (!storage) return -1;
    uv_mutex_lock(&storage->lock);
    int rc = _dcu_storage_flush_locked(storage);
    uv_mutex_unlock(&storage->lock);
    return rc;
}

int dcu_storage_query_freeze(dcu_storage_t* storage, const char* addr, uint32_t freeze_oad,
                             uint64_t start_time, uint64_t end_time,
                             dcu_freeze_record_t* out_records, uint16_t max_records,
                             uint16_t* out_count) {
    if (!storage || !addr || !out_records || !out_count) return -1;
    *out_count = 0;
    sqlite3_stmt* stmt;
    const char* query_sql =
        "SELECT meter_address, freeze_oad, freeze_time, source_oad, frozen_value FROM "
        "dcu_freeze_history WHERE meter_address = ? AND freeze_oad = ? AND freeze_time >= ? AND "
        "freeze_time <= ? ORDER BY freeze_time ASC;";
    if (sqlite3_prepare_v2(storage->db, query_sql, -1, &stmt, NULL) != SQLITE_OK) return -2;
    sqlite3_bind_text(stmt, 1, addr, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)freeze_oad);
    sqlite3_bind_int64(stmt, 3, (sqlite3_int64)start_time);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)end_time);
    while (sqlite3_step(stmt) == SQLITE_ROW && *out_count < max_records) {
        dcu_freeze_record_t* rec = &out_records[*out_count];
        strncpy(rec->meter_address, (const char*)sqlite3_column_text(stmt, 0),
                STORAGE_ADDR_LEN - 1);
        rec->meter_address[STORAGE_ADDR_LEN - 1] = '\0';
        rec->freeze_oad = (uint32_t)sqlite3_column_int64(stmt, 1);
        rec->freeze_time = (uint64_t)sqlite3_column_int64(stmt, 2);
        rec->source_oad = (uint32_t)sqlite3_column_int64(stmt, 3);
        rec->frozen_value = sqlite3_column_double(stmt, 4);
        (*out_count)++;
    }
    sqlite3_finalize(stmt);
    return 0;
}

int dcu_storage_count_freezes(dcu_storage_t* storage, uint16_t* out_count) {
    if (!storage || !out_count) return -1;
    sqlite3_stmt* stmt;
    int ret =
        sqlite3_prepare_v2(storage->db, "SELECT count(*) FROM dcu_freeze_history", -1, &stmt, NULL);
    if (ret != SQLITE_OK) return -3;

    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_count = (uint16_t)sqlite3_column_int(stmt, 0);
    } else {
        *out_count = 0;
    }
    sqlite3_finalize(stmt);
    return 0;
}

int dcu_storage_param_save(dcu_storage_t* storage, uint16_t oi, uint8_t attr, const uint8_t* buf,
                           size_t len, const char* source) {
    if (!storage || !storage->db || !buf || len == 0 || len > 64 || !source) return -1;
    if (sqlite3_exec(storage->db, "BEGIN IMMEDIATE TRANSACTION;", NULL, NULL, NULL) != SQLITE_OK) {
        return -2;
    }

    sqlite3_stmt* stmt = NULL;
    uint8_t old_blob[64];
    bool has_old = false;
    int old_len = 0;
    int rc = -3;
    int step = 0;
    int n = 0;
    const void* p = NULL;
    sqlite3_int64 now = 0;

    if (sqlite3_prepare_v2(storage->db, "SELECT value FROM dcu_params WHERE oi = ? AND attr = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        goto rollback;
    }
    sqlite3_bind_int(stmt, 1, (int)oi);
    sqlite3_bind_int(stmt, 2, (int)attr);
    step = sqlite3_step(stmt);
    if (step == SQLITE_ROW) {
        n = sqlite3_column_bytes(stmt, 0);
        p = sqlite3_column_blob(stmt, 0);
        if (n <= 0 || n > (int)sizeof(old_blob) || !p) {
            sqlite3_finalize(stmt);
            stmt = NULL;
            goto rollback;
        }
        memcpy(old_blob, p, (size_t)n);
        old_len = n;
        has_old = true;
    } else if (step != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        stmt = NULL;
        goto rollback;
    }
    sqlite3_finalize(stmt);
    stmt = NULL;

    now = (sqlite3_int64)time(NULL);
    if (sqlite3_prepare_v2(storage->db,
                           "INSERT OR REPLACE INTO dcu_params (oi, attr, value, updated_at) "
                           "VALUES (?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        goto rollback;
    }
    sqlite3_bind_int(stmt, 1, (int)oi);
    sqlite3_bind_int(stmt, 2, (int)attr);
    sqlite3_bind_blob(stmt, 3, buf, (int)len, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 4, now);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        stmt = NULL;
        goto rollback;
    }
    sqlite3_finalize(stmt);
    stmt = NULL;

    if (sqlite3_prepare_v2(storage->db,
                           "INSERT INTO dcu_param_audit (oi, attr, changed_at, source, old_value, "
                           "new_value) VALUES (?, ?, ?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        goto rollback;
    }
    sqlite3_bind_int(stmt, 1, (int)oi);
    sqlite3_bind_int(stmt, 2, (int)attr);
    sqlite3_bind_int64(stmt, 3, now);
    sqlite3_bind_text(stmt, 4, source, -1, SQLITE_TRANSIENT);
    if (has_old) {
        sqlite3_bind_blob(stmt, 5, old_blob, old_len, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 5);
    }
    sqlite3_bind_blob(stmt, 6, buf, (int)len, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        sqlite3_finalize(stmt);
        stmt = NULL;
        goto rollback;
    }
    sqlite3_finalize(stmt);

    if (sqlite3_exec(storage->db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
        sqlite3_exec(storage->db, "ROLLBACK;", NULL, NULL, NULL);
        return -4;
    }
    return 0;

rollback:
    if (stmt) sqlite3_finalize(stmt);
    sqlite3_exec(storage->db, "ROLLBACK;", NULL, NULL, NULL);
    return rc;
}

int dcu_storage_param_load(dcu_storage_t* storage, uint16_t oi, uint8_t attr, uint8_t* buf,
                           size_t cap, size_t* len) {
    if (!storage || !storage->db || !buf || !len) return -1;

    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(storage->db, "SELECT value FROM dcu_params WHERE oi = ? AND attr = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -2;
    }
    sqlite3_bind_int(stmt, 1, (int)oi);
    sqlite3_bind_int(stmt, 2, (int)attr);

    int rc = -3;
    int step = sqlite3_step(stmt);
    if (step == SQLITE_ROW) {
        int n = sqlite3_column_bytes(stmt, 0);
        const void* p = sqlite3_column_blob(stmt, 0);
        if (n > 0 && (size_t)n <= cap && p) {
            memcpy(buf, p, (size_t)n);
            *len = (size_t)n;
            rc = 0;
        }
    } else if (step == SQLITE_DONE) {
        rc = 1;
    }
    sqlite3_finalize(stmt);
    return rc;
}

int dcu_storage_begin_trans(dcu_storage_t* storage) {
    if (!storage || !storage->db) return -1;
    return sqlite3_exec(storage->db, "BEGIN IMMEDIATE TRANSACTION;", NULL, NULL, NULL) == SQLITE_OK
               ? 0
               : -1;
}

int dcu_storage_commit_trans(dcu_storage_t* storage) {
    if (!storage || !storage->db) return -1;
    return sqlite3_exec(storage->db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

int dcu_storage_rollback_trans(dcu_storage_t* storage) {
    if (!storage || !storage->db) return -1;
    return sqlite3_exec(storage->db, "ROLLBACK;", NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

void dcu_storage_destroy(dcu_storage_t* storage) {
    if (!storage) return;
    if (storage->timer_active) {
        uv_timer_stop(&storage->flush_timer);
        if (!uv_is_closing((uv_handle_t*)&storage->flush_timer)) {
            uv_close((uv_handle_t*)&storage->flush_timer, NULL);
        }
        storage->timer_active = false;
    }
    if (storage->gc_timer_active) {
        uv_timer_stop(&storage->gc_timer);
        if (!uv_is_closing((uv_handle_t*)&storage->gc_timer)) {
            uv_close((uv_handle_t*)&storage->gc_timer, NULL);
        }
        storage->gc_timer_active = false;
    }
    /* Detach an in-flight GC job without pumping storage->loop: the worker
     * checks cancel between chunks and the loop's after callback frees the job. */
    dcu_gc_job_t* job = storage->gc_job;
    if (job) {
        atomic_store(&job->cancel, true);
        atomic_store(&job->detached, true);
        job->storage = NULL;
        storage->gc_job = NULL;
    }
    storage->gc_in_flight = false;
    dcu_storage_flush(storage);
    if (storage->stmt_freeze) {
        sqlite3_finalize(storage->stmt_freeze);
        storage->stmt_freeze = NULL;
    }
    if (storage->stmt_trim_freeze) {
        sqlite3_finalize(storage->stmt_trim_freeze);
        storage->stmt_trim_freeze = NULL;
    }
    if (storage->db) {
        sqlite3_close(storage->db);
        storage->db = NULL;
    }
    free(storage->db_path);
    storage->db_path = NULL;
    uv_mutex_destroy(&storage->gc_lock);
    uv_mutex_destroy(&storage->lock);
}
