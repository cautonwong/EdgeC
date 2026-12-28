/**
 * @file sqlite_service.c
 * @brief 终极版工业级持久化引擎 (支持 BLOB 参数、时序分表、自动迁移)
 */
#include "sqlite_service.h"
#include <uv.h>

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>

#include "edge_log.h"
#include "sqlite_service_internal.h"


// --- 存储空间审计 (Task 8) ---
#include <sys/stat.h>

/* Setting the pragma on an existing DB changes nothing without a one-time
 * VACUUM; without this, GC deletes rows but never reclaims the file. */
static void _ensure_auto_vacuum(sqlite3 *db) {
    if (sqlite3_exec(db, "PRAGMA auto_vacuum=INCREMENTAL;", NULL, NULL, NULL) != SQLITE_OK) {
        LOG_WARN(LOG_CAT_CORE, "DB: cannot set auto_vacuum: %s", sqlite3_errmsg(db));
        return;
    }
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "PRAGMA auto_vacuum;", -1, &stmt, NULL) != SQLITE_OK) return;
    int mode = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : -1;
    sqlite3_finalize(stmt);
    if (mode == 2) return;
    if (sqlite3_exec(db, "VACUUM;", NULL, NULL, NULL) == SQLITE_OK) {
        LOG_INFO(LOG_CAT_CORE, "DB: enabled incremental auto_vacuum (one-time VACUUM)");
    } else {
        LOG_WARN(LOG_CAT_CORE, "DB: auto_vacuum VACUUM failed: %s", sqlite3_errmsg(db));
    }
}

static uint64_t _file_bytes(const char *path) {
    struct stat st;
    return path && stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
}

/* Quota covers the main DB and the WAL sidecar: a WAL that never checkpoints
 * is exactly how the old check missed a full disk. */
static uint64_t _db_total_bytes(const char *db_path) {
    size_t len = strlen(db_path);
    char *wal = malloc(len + 5);
    if (!wal) return _file_bytes(db_path);
    snprintf(wal, len + 5, "%s-wal", db_path);
    uint64_t total = _file_bytes(db_path) + _file_bytes(wal);
    free(wal);
    return total;
}

static int _drop_oldest_shard(sqlite3 *db, const char *db_path, const char *current_shard) {
    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "SELECT name FROM sqlite_master WHERE type='table' AND name GLOB 'telemetry_[0-9]*' "
        "ORDER BY name ASC;";
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB GC: shard list failed: %s", sqlite3_errmsg(db));
        return -1;
    }
    char names[256][64];
    size_t count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && count < 256) {
        const char *name = (const char *)sqlite3_column_text(stmt, 0);
        if (!name) continue;
        snprintf(names[count], sizeof(names[count]), "%s", name);
        count++;
    }
    sqlite3_finalize(stmt);
    if (count <= 1) {
        LOG_WARN(LOG_CAT_CORE, "DB GC: refusing to drop the sole telemetry shard (%.2f MiB)",
                 (double)_db_total_bytes(db_path) / (1024.0 * 1024.0));
        return 0;
    }
    const char *victim = NULL;
    for (size_t i = 0; i < count; i++) {
        if (current_shard && current_shard[0] && strcmp(names[i], current_shard) == 0) continue;
        victim = names[i];
        break;
    }
    if (!victim) return 0;
    char *drop_sql = sqlite3_mprintf("DROP TABLE \"%w\";", victim);
    if (!drop_sql) return -1;
    rc = sqlite3_exec(db, drop_sql, NULL, NULL, NULL);
    sqlite3_free(drop_sql);
    if (rc != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB GC: drop %s failed: %s", victim, sqlite3_errmsg(db));
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "DB GC: dropped oldest shard %s", victim);
    return 1;
}

static int _trim_telemetry_10pct(sqlite3 *db) {
    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, "SELECT count(*) FROM telemetry;", -1, &stmt, NULL);
    if (rc != SQLITE_OK) return -1;
    sqlite3_int64 rows = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) rows = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    if (rows <= 1) return 0;
    sqlite3_int64 batch = rows / 10;
    if (batch < 1) batch = 1;
    /* telemetry is WITHOUT ROWID: address the declared primary key. */
    const char *sql = "DELETE FROM telemetry WHERE (wall_ts_us, tag_id) IN "
                      "(SELECT wall_ts_us, tag_id FROM telemetry ORDER BY wall_ts_us ASC "
                      "LIMIT ?);";
    rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) return -1;
    sqlite3_bind_int64(stmt, 1, batch);
    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) {
        LOG_ERROR(LOG_CAT_CORE, "DB GC: telemetry trim failed: %s", sqlite3_errmsg(db));
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "DB GC: trimmed %lld oldest telemetry row(s)",
             (long long)batch);
    return 1;
}

static int _gc_run_on(sqlite3 *db, const char *db_path, storage_strategy_t strategy,
                      const char *current_shard, uint32_t max_db_size_mb) {
    if (!db || !db_path || max_db_size_mb == 0) return 0;
    uint64_t limit = (uint64_t)max_db_size_mb * 1024ULL * 1024ULL;
    uint64_t total = _db_total_bytes(db_path);
    if (total <= limit) return 0;

    LOG_WARN(LOG_CAT_CORE, "DB: %.2f MiB (DB+WAL) exceeds limit %u MB; running GC",
             (double)total / (1024.0 * 1024.0), max_db_size_mb);
    int cleaned = 0;
    if (strategy == STRATEGY_SHARDING) {
        cleaned = _drop_oldest_shard(db, db_path, current_shard);
    } else {
        cleaned = _trim_telemetry_10pct(db);
    }
    if (cleaned < 0) return -1;
    /* Flush the WAL first; without this the main file never shrinks and the
     * quota only sees the sidecar. */
    (void)sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", NULL, NULL, NULL);
    int rc = sqlite3_exec(db, "PRAGMA incremental_vacuum;", NULL, NULL, NULL);
    if (rc != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB GC: incremental_vacuum failed: %s", sqlite3_errmsg(db));
        return -1;
    }
    return cleaned;
}

static void _gc_copy_current_shard(sqlite_svc_t *svc, char *out, size_t out_size) {
    out[0] = '\0';
    if (svc->config.strategy != STRATEGY_SHARDING) return;
    uv_mutex_lock(&svc->shard_lock);
    snprintf(out, out_size, "%s", svc->current_shard);
    uv_mutex_unlock(&svc->shard_lock);
}

static void _gc_worker(uv_work_t *req) {
    sqlite_svc_t *svc = (sqlite_svc_t *)req->data;
    char current_shard[64];
    _gc_copy_current_shard(svc, current_shard, sizeof(current_shard));
    int result = 0;
    const char *db_path = svc->config.db_path;
    if (!db_path || db_path[0] == '\0' || strcmp(db_path, ":memory:") == 0) {
        result = 0;
    } else {
        sqlite3 *db = NULL;
        if (sqlite3_open(db_path, &db) != SQLITE_OK) {
            LOG_ERROR(LOG_CAT_CORE, "DB GC: worker open failed: %s",
                      db ? sqlite3_errmsg(db) : "out of memory");
            if (db) sqlite3_close(db);
            result = -1;
        } else {
            sqlite3_busy_timeout(db, 5000);
            (void)sqlite3_exec(db, "PRAGMA temp_store=MEMORY;", NULL, NULL, NULL);
            uv_mutex_lock(&svc->gc_lock);
            result = _gc_run_on(db, db_path, svc->config.strategy, current_shard,
                                svc->config.max_db_size_mb);
            uv_mutex_unlock(&svc->gc_lock);
            sqlite3_close(db);
        }
    }
    svc->gc_result = result;
}

static void _gc_after(uv_work_t *req, int status) {
    sqlite_svc_t *svc = (sqlite_svc_t *)req->data;
    if (status != 0 && svc->gc_result == 0) svc->gc_result = -1;
    if (svc->gc_result < 0) {
        LOG_WARN(LOG_CAT_CORE, "DB GC: async worker failed (status=%d)", status);
    }
    svc->gc_busy = false;
}

static int _gc_start_async(sqlite_svc_t *svc) {
    if (!svc || !svc->loop || !svc->db || !svc->config.db_path ||
        svc->config.max_db_size_mb == 0) {
        return 0;
    }
    if (svc->config.db_path[0] == '\0' || strcmp(svc->config.db_path, ":memory:") == 0) {
        return 0; /* :memory: cannot be shared with a thread-pool connection */
    }
    if (svc->gc_busy) return 0;
    svc->gc_busy = true;
    svc->gc_result = 0;
    svc->gc_work_req.data = svc;
    int rc = uv_queue_work(svc->loop, &svc->gc_work_req, _gc_worker, _gc_after);
    if (rc != 0) {
        svc->gc_busy = false;
        LOG_WARN(LOG_CAT_CORE, "DB GC: uv_queue_work failed: %s", uv_strerror(rc));
        return -1;
    }
    return 0;
}

int sqlite_svc_gc_async(sqlite_svc_t *svc) {
    return _gc_start_async(svc);
}

int sqlite_svc_gc_now(sqlite_svc_t *svc) {
    if (!svc || !svc->db || !svc->config.db_path || svc->config.max_db_size_mb == 0) return 0;
    char current_shard[64];
    _gc_copy_current_shard(svc, current_shard, sizeof(current_shard));
    uv_mutex_lock(&svc->gc_lock);
    int rc = _gc_run_on(svc->db, svc->config.db_path, svc->config.strategy, current_shard,
                        svc->config.max_db_size_mb);
    uv_mutex_unlock(&svc->gc_lock);
    return rc;
}

static void _on_storage_gc(uv_timer_t *handle) {
    (void)_gc_start_async((sqlite_svc_t *)handle->data);
}

// --- 1. 内部工具 ---

static void _get_shard_table(uint64_t ts, char *out) {
    time_t sec = (time_t)(ts / 1000);
    struct tm t;
    gmtime_r(&sec, &t);
    snprintf(out, 64, "telemetry_%04d%02d", t.tm_year + 1900, t.tm_mon + 1);
}

/* 分表按月命名，月份来自记录墙钟 (epoch µs)。 */
static void _get_shard_table_us(uint64_t wall_ts_us, char *out) {
    time_t sec = (time_t)(wall_ts_us / 1000000ULL);
    struct tm t;
    gmtime_r(&sec, &t);
    snprintf(out, 64, "telemetry_%04d%02d", t.tm_year + 1900, t.tm_mon + 1);
}

static uint64_t _realtime_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
}

/* 插入边界的墙钟：严格递增，同一微秒的突发也不会撞 (wall_ts_us, tag_id) 主键。 */
static uint64_t _next_wall_us(sqlite_svc_t *svc) {
    uint64_t now = _realtime_us();
    uint64_t last = atomic_load_explicit(&svc->last_wall_us, memory_order_relaxed);
    for (;;) {
        uint64_t next = now > last ? now : last + 1;
        if (atomic_compare_exchange_weak_explicit(&svc->last_wall_us, &last, next,
                                                  memory_order_relaxed, memory_order_relaxed)) {
            return next;
        }
    }
}

static void _note_wall_us(sqlite_svc_t *svc, uint64_t wall_ts_us) {
    uint64_t last = atomic_load_explicit(&svc->last_wall_us, memory_order_relaxed);
    while (last < wall_ts_us &&
           !atomic_compare_exchange_weak_explicit(&svc->last_wall_us, &last, wall_ts_us,
                                                  memory_order_relaxed, memory_order_relaxed)) {
    }
}

static bool _table_exists(sqlite3 *db, const char *table_name) {
    sqlite3_stmt *stmt = NULL;
    bool exists = false;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name = ?;", -1,
                           &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, table_name, -1, SQLITE_STATIC);
        exists = (sqlite3_step(stmt) == SQLITE_ROW);
        sqlite3_finalize(stmt);
    }
    return exists;
}

bool edge_sqlite_table_has_wall_us(sqlite3 *db, const char *table_name) {
    sqlite3_stmt *stmt = NULL;
    bool has = false;
    if (sqlite3_prepare_v2(db,
                           "SELECT 1 FROM pragma_table_info(?) WHERE name = 'wall_ts_us';", -1,
                           &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, table_name, -1, SQLITE_STATIC);
        has = (sqlite3_step(stmt) == SQLITE_ROW);
        sqlite3_finalize(stmt);
    }
    return has;
}

/* 旧形状分表不能静默复用：迁移没跑到或库被降级时 fail closed，让调用方看到失败。 */
static int _ensure_shard_exists(sqlite3 *db, const char *table_name, char *current_shard,
                                size_t current_shard_size) {
    if (strcmp(table_name, current_shard) == 0) return 0;
    if (_table_exists(db, table_name)) {
        if (!edge_sqlite_table_has_wall_us(db, table_name)) {
            LOG_ERROR(LOG_CAT_CORE,
                      "DB: shard %s has no wall_ts_us column (stale schema); reopen to migrate",
                      table_name);
            return -1;
        }
        snprintf(current_shard, current_shard_size, "%s", table_name);
        return 0;
    }
    char sql[320];
    snprintf(sql, sizeof(sql),
             "CREATE TABLE IF NOT EXISTS %s (wall_ts_us INTEGER NOT NULL, tag_id INT NOT NULL, "
             "ts INT, val REAL, q INT, synced INT DEFAULT 0, "
             "PRIMARY KEY(wall_ts_us, tag_id)) WITHOUT ROWID;",
             table_name);
    if (sqlite3_exec(db, sql, 0, 0, 0) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: cannot create shard %s: %s", table_name, sqlite3_errmsg(db));
        return -1;
    }
    snprintf(current_shard, current_shard_size, "%s", table_name);
    return 0;
}


// --- 3. 异步/同步冲刷逻辑 ---

/* 刷新 worker 用自己的连接。共用 loop 连接会让 worker 的 BEGIN/COMMIT
 * 把 loop 线程的一条语句卷进同一个事务；:memory: 无法跨连接共享，退回 db。 */
static sqlite3 *flush_connection(sqlite_svc_t *svc) {
    if (svc->flush_db) return svc->flush_db;
    if (svc->config.db_path[0] == '\0' || strcmp(svc->config.db_path, ":memory:") == 0) {
        return svc->db;
    }
    sqlite3 *db = NULL;
    if (sqlite3_open(svc->config.db_path, &db) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: flush connection open failed: %s",
                  db ? sqlite3_errmsg(db) : "out of memory");
        if (db) sqlite3_close(db);
        return svc->db;
    }
    sqlite3_busy_timeout(db, 5000);
    sqlite3_exec(db, "PRAGMA synchronous=NORMAL; PRAGMA temp_store=MEMORY;", NULL, NULL, NULL);
    svc->flush_db = db;
    return db;
}

static int _flush_batch_internal(sqlite_svc_t *svc, sqlite3 *db, data_batch_t *batch) {
    if (!svc || !db || !batch || batch->count == 0) return 0;

    char *err = NULL;
    if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, &err) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: flush cannot begin: %s", err ? err : "Unknown");
        sqlite3_free(err);
        return -1;
    }

    int rc = 0;
    sqlite3_stmt *stmt = NULL;
    const char *current_table = NULL;
    uint64_t prev_wall_us = 0;
    /* Keep the shard cache local until COMMIT succeeds: a rolled-back CREATE
     * must not make the retry believe the shard already exists. */
    char shard_cache[64];
    if (svc->config.strategy == STRATEGY_SHARDING) {
        _gc_copy_current_shard(svc, shard_cache, sizeof(shard_cache));
    } else {
        shard_cache[0] = '\0';
    }

    for (int i = 0; i < batch->count && rc == 0; i++) {
        PipeMsg *msg = &batch->buffer[i];
        uint64_t wall_ts_us = batch->wall_ts_us ? batch->wall_ts_us[i] : _realtime_us();
        if (!batch->wall_ts_us && wall_ts_us <= prev_wall_us) wall_ts_us = prev_wall_us + 1;
        prev_wall_us = wall_ts_us;
        const char *table = "telemetry";
        char shard_name[64];
        if (svc->config.strategy == STRATEGY_SHARDING) {
            _get_shard_table_us(wall_ts_us, shard_name);
            if (_ensure_shard_exists(db, shard_name, shard_cache, sizeof(shard_cache)) != 0) {
                rc = -1;
                break;
            }
            table = shard_name;
        }

        if (current_table == NULL || strcmp(table, current_table) != 0) {
            if (stmt) sqlite3_finalize(stmt);
            char sql[256];
            snprintf(sql, sizeof(sql),
                     "INSERT OR REPLACE INTO %s (wall_ts_us, tag_id, ts, val, q) "
                     "VALUES (?,?,?,?,?)",
                     table);
            if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) {
                LOG_ERROR(LOG_CAT_CORE, "DB: flush prepare failed for %s: %s", table,
                          sqlite3_errmsg(db));
                stmt = NULL;
                rc = -1;
                break;
            }
            current_table = table;
        }

        sqlite3_bind_int64(stmt, 1, (sqlite3_int64)wall_ts_us);
        sqlite3_bind_int(stmt, 2, (int)msg->tag_id);
        sqlite3_bind_int64(stmt, 3, (sqlite3_int64)msg->ts);
        sqlite3_bind_double(stmt, 4, msg->payload.val.f);
        sqlite3_bind_int(stmt, 5, (int)msg->quality);

        if (sqlite3_step(stmt) != SQLITE_DONE) {
            LOG_ERROR(LOG_CAT_CORE, "DB: flush insert failed for %s: %s", table,
                      sqlite3_errmsg(db));
            rc = -1;
            break;
        }
        sqlite3_reset(stmt);
    }

    if (stmt) sqlite3_finalize(stmt);

    if (rc == 0 && sqlite3_exec(db, "COMMIT;", NULL, NULL, &err) != SQLITE_OK) {
        LOG_ERROR(LOG_CAT_CORE, "DB: flush commit failed: %s", err ? err : "Unknown");
        sqlite3_free(err);
        rc = -1;
    }
    if (rc != 0) {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
        return rc;
    }
    if (svc->config.strategy == STRATEGY_SHARDING && shard_cache[0]) {
        uv_mutex_lock(&svc->shard_lock);
        snprintf(svc->current_shard, sizeof(svc->current_shard), "%s", shard_cache);
        uv_mutex_unlock(&svc->shard_lock);
    }
    return rc;
}

static void _worker_flush_cb(uv_work_t *req) {
    sqlite_svc_t *svc = (sqlite_svc_t *)req->data;
    data_batch_t *batch = svc->flush_buf;
    svc->last_flush_rc = 0;
    if (!batch || batch->count == 0) return;
    svc->last_flush_rc = _flush_batch_internal(svc, flush_connection(svc), batch);
    if (svc->last_flush_rc != 0) {
        LOG_ERROR(LOG_CAT_CORE, "DB: async flush failed; %d row(s) kept for retry", batch->count);
    }
}

int sqlite_svc_flush(sqlite_svc_t *svc) {
    if (!svc || !svc->db) return -1;
    int rc = 0;
    if (svc->active_buf) {
        uv_mutex_lock(&svc->buf_lock);
        if (svc->active_buf->count > 0) {
            rc = _flush_batch_internal(svc, svc->db, svc->active_buf);
            if (rc == 0) svc->active_buf->count = 0;
        }
        uv_mutex_unlock(&svc->buf_lock);
    }
    return rc;
}

static void _after_flush_cb(uv_work_t *req, int status) {
    (void)status;
    sqlite_svc_t *svc = (sqlite_svc_t *)req->data;
    if (svc->last_flush_rc == 0) {
        svc->flush_buf->count = 0;
    } else {
        LOG_ERROR(LOG_CAT_CORE, "DB: async flush failed; keeping %d row(s) for retry",
                  svc->flush_buf->count);
    }
    svc->is_flushing = 0;
    atomic_store_explicit(&svc->is_busy, false, memory_order_release);
}

static int _trigger_flush(sqlite_svc_t *svc) {
    if (svc->is_flushing || !svc->active_buf) return -1;
    if (svc->flush_buf->count == 0) {
        if (svc->active_buf->count == 0) return -1;
        uv_mutex_lock(&svc->buf_lock);
        data_batch_t *tmp = svc->active_buf;
        svc->active_buf = svc->flush_buf;
        svc->flush_buf = tmp;
        uv_mutex_unlock(&svc->buf_lock);
    }
    /* flush_buf 非空说明上一轮异步刷盘失败，优先重试它；新数据留在 active 下一轮。 */
    svc->is_flushing = 1;
    atomic_store_explicit(&svc->is_busy, true, memory_order_release);
    svc->work_req.data = svc;
    int rc = uv_queue_work(svc->loop, &svc->work_req, _worker_flush_cb, _after_flush_cb);
    if (rc != 0) {
        svc->is_flushing = 0;
        atomic_store_explicit(&svc->is_busy, false, memory_order_release);
    }
    return rc;
}

static void _on_timer(uv_timer_t *handle) {
    _trigger_flush((sqlite_svc_t *)handle->data);
}

// --- 4. 公开 API (核心补强) ---

sqlite_svc_t *sqlite_svc_create_in(sqlite_svc_storage_t *storage, uv_loop_t *loop, sqlite_config_t *cfg,
                                   PipeMsg *active_buf_mem, int active_capacity,
                                   PipeMsg *flush_buf_mem, int flush_capacity) {
    if (!storage || !cfg) return NULL;
    _Static_assert(sizeof(struct sqlite_svc_s) <= sizeof(sqlite_svc_storage_t), "sqlite_svc_t exceeds storage");
    sqlite_svc_t *svc = (sqlite_svc_t *)storage;
    memset(svc, 0, sizeof(sqlite_svc_t));
    atomic_init(&svc->last_wall_us, 0);
    svc->loop = loop;
    svc->config = *cfg;
    svc->is_allocated = false;
    if (sqlite3_open(cfg->db_path, &svc->db) != SQLITE_OK) {
        return NULL;
    }
    sqlite3_busy_timeout(svc->db, 5000);
    _ensure_auto_vacuum(svc->db);
    if (edge_sqlite_migrate_schema(svc) != 0) {
        sqlite3_close(svc->db);
        svc->db = NULL;
        return NULL;
    }
    sqlite3_exec(svc->db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA temp_store=MEMORY; PRAGMA wal_autocheckpoint=1000;", NULL, NULL, NULL);
    if (cfg->strategy == STRATEGY_SERIES || cfg->strategy == STRATEGY_SHARDING) {
        /* Caller-allocated storage contract: a placement constructor must not fall back
         * to the heap. Missing buffers are a programming error, not a reason to malloc
         * (#411). `sqlite_svc_create()` keeps the owning variant for dynamic use. */
        if (!active_buf_mem || active_capacity <= 0 || !flush_buf_mem || flush_capacity <= 0) {
            sqlite3_close(svc->db);
            svc->db = NULL;
            return NULL;
        }
        svc->active_buf = &svc->static_active_buf;
        svc->flush_buf = &svc->static_flush_buf;
        svc->active_buf->buffer = active_buf_mem;
        svc->active_buf->capacity = active_capacity;
        svc->flush_buf->buffer = flush_buf_mem;
        svc->flush_buf->capacity = flush_capacity;
        /* 零分配契约没有墙钟数组；该路径按 flush 时刻补采墙钟。SnF 走 LITE。 */
        svc->active_buf->wall_ts_us = NULL;
        svc->flush_buf->wall_ts_us = NULL;
        svc->are_buffers_allocated = false;
        uv_mutex_init(&svc->buf_lock);
        uv_mutex_init(&svc->shard_lock);
        uv_timer_init(loop, &svc->flush_timer);
        svc->flush_timer.data = svc;
        int interval = cfg->flush_interval_ms > 0 ? cfg->flush_interval_ms : 1000;
        uv_timer_start(&svc->flush_timer, _on_timer, (uint64_t)interval, (uint64_t)interval);
    }

    // 初始化 GC 定时器 (每分钟检查一次)
    uv_mutex_init(&svc->gc_lock);
    uv_timer_init(loop, &svc->gc_timer);
    svc->gc_timer.data = svc;
    uv_timer_start(&svc->gc_timer, _on_storage_gc, 60000, 60000);

    atomic_init(&svc->is_busy, false);
    return svc;
}

sqlite_svc_t *sqlite_svc_create_ex(uv_loop_t *loop, sqlite_config_t *cfg, int *out_error) {
    if (out_error) *out_error = 0;
    if (!cfg) {
        if (out_error) *out_error = -1;
        return NULL;
    }
    sqlite_svc_t *svc = calloc(1, sizeof(sqlite_svc_t));
    if (!svc) {
        if (out_error) *out_error = -1;
        return NULL;
    }
    svc->is_allocated = true;
    svc->loop = loop;
    svc->config = *cfg;
    atomic_init(&svc->last_wall_us, 0);
    if (sqlite3_open(cfg->db_path, &svc->db) != SQLITE_OK) {
        if (svc->db) sqlite3_close(svc->db);
        free(svc);
        if (out_error) *out_error = -1;
        return NULL;
    }
    sqlite3_busy_timeout(svc->db, 5000);
    _ensure_auto_vacuum(svc->db);
    int migrate_rc = edge_sqlite_migrate_schema(svc);
    if (migrate_rc != 0) {
        sqlite3_close(svc->db);
        free(svc);
        if (out_error) *out_error = migrate_rc;
        return NULL;
    }
    sqlite3_exec(svc->db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL; PRAGMA temp_store=MEMORY; PRAGMA wal_autocheckpoint=1000;", NULL, NULL, NULL);
    if (cfg->strategy == STRATEGY_SERIES || cfg->strategy == STRATEGY_SHARDING) {
        svc->active_buf = &svc->static_active_buf;
        svc->flush_buf = &svc->static_flush_buf;
        int bsize = cfg->batch_size > 0 ? cfg->batch_size : 100;
        size_t msg_bytes = sizeof(PipeMsg) * (size_t)bsize;
        size_t wall_bytes = sizeof(uint64_t) * (size_t)bsize;
        /* 一个块装下 active/flush 的 PipeMsg 与墙钟数组：模块 heap 调用不增长，
         * flush 交换的是 data_batch_t 指针，释放时只认这个块基址。 */
        uint8_t *block = malloc(2 * (msg_bytes + wall_bytes));
        if (!block) {
            sqlite3_close(svc->db);
            free(svc);
            if (out_error) *out_error = -1;
            return NULL;
        }
        svc->batch_block = block;
        svc->active_buf->buffer = (PipeMsg *)block;
        svc->active_buf->wall_ts_us = (uint64_t *)(block + msg_bytes);
        svc->flush_buf->buffer = (PipeMsg *)(block + msg_bytes + wall_bytes);
        svc->flush_buf->wall_ts_us = (uint64_t *)(block + 2 * msg_bytes + wall_bytes);
        svc->active_buf->capacity = bsize;
        svc->flush_buf->capacity = bsize;
        svc->are_buffers_allocated = true;
        uv_mutex_init(&svc->buf_lock);
        uv_mutex_init(&svc->shard_lock);
        uv_timer_init(loop, &svc->flush_timer);
        svc->flush_timer.data = svc;
        int interval = cfg->flush_interval_ms > 0 ? cfg->flush_interval_ms : 1000;
        uv_timer_start(&svc->flush_timer, _on_timer, (uint64_t)interval, (uint64_t)interval);
    }

    // 初始化 GC 定时器 (每分钟检查一次)
    uv_mutex_init(&svc->gc_lock);
    uv_timer_init(loop, &svc->gc_timer);
    svc->gc_timer.data = svc;
    uv_timer_start(&svc->gc_timer, _on_storage_gc, 60000, 60000);

    atomic_init(&svc->is_busy, false);
    return svc;
}

sqlite_svc_t *sqlite_svc_create(uv_loop_t *loop, sqlite_config_t *cfg) {
    return sqlite_svc_create_ex(loop, cfg, NULL);
}

int sqlite_svc_set_param(sqlite_svc_t *svc, const char *product, uint32_t tag_id, const void *val,
                         size_t len) {
    if (!svc || !product || !val) return -1;
    sqlite3_stmt *stmt;
    const char *sql =
        "INSERT OR REPLACE INTO edge_settings (product, tag_id, val) VALUES (?, ?, ?);";
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_text(stmt, 1, product, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 2, (int)tag_id);
    sqlite3_bind_blob(stmt, 3, val, (int)len, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}

int sqlite_svc_get_param(sqlite_svc_t *svc, const char *product, uint32_t tag_id, void *buf,
                         size_t buflen) {
    if (!svc || !product || !buf) return -1;
    sqlite3_stmt *stmt;
    int bytes_read = -1;
    const char *sql = "SELECT val FROM edge_settings WHERE product=? AND tag_id=?;";
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, product, -1, SQLITE_STATIC);
        sqlite3_bind_int(stmt, 2, (int)tag_id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const void *blob = sqlite3_column_blob(stmt, 0);
            int len = sqlite3_column_bytes(stmt, 0);
            if (blob && len > 0) {
                bytes_read = (len < (int)buflen) ? len : (int)buflen;
                memcpy(buf, blob, (size_t)bytes_read);
            }
        }
        sqlite3_finalize(stmt);
    }
    return bytes_read;
}

static int _insert_impl(sqlite_svc_t *svc, const PipeMsg *msg, uint64_t wall_ts_us,
                        bool store_wall) {
    // [Backpressure] 简单背压：如果后台正在高载刷盘且缓冲区已满，则丢弃数据
    if (atomic_load_explicit(&svc->is_busy, memory_order_acquire)) {
        if (svc->active_buf && svc->active_buf->count >= svc->active_buf->capacity) {
            svc->total_dropped++;
            return -1;
        }
    }

    if (svc->config.strategy == STRATEGY_LITE) {
        char sql[256];
        snprintf(sql, sizeof(sql),
                 "INSERT OR REPLACE INTO telemetry (wall_ts_us, tag_id, ts, val, q) "
                 "VALUES (%llu, %u, %llu, %f, %u);",
                 (unsigned long long)wall_ts_us, msg->tag_id, (unsigned long long)msg->ts,
                 msg->payload.val.f, msg->quality);
        return sqlite3_exec(svc->db, sql, 0, 0, 0) == SQLITE_OK ? 0 : -1;
    }
    if (!svc->active_buf) return -1;
    if (store_wall && !svc->active_buf->wall_ts_us) {
        /* 零分配 SERIES 没有逐条墙钟存储：insert_at 不能静默改成 flush 时刻。 */
        LOG_ERROR(LOG_CAT_CORE,
                  "DB: insert_at needs the owning constructor (no wall storage in the "
                  "zero-alloc SERIES path); use sqlite_svc_insert() there");
        return -1;
    }
    uv_mutex_lock(&svc->buf_lock);
    if (svc->active_buf->count < svc->active_buf->capacity) {
        int slot = svc->active_buf->count;
        svc->active_buf->buffer[slot] = *msg;
        if (store_wall) svc->active_buf->wall_ts_us[slot] = wall_ts_us;
        svc->active_buf->count++;
    } else {
        // 缓冲区溢出，触发紧急刷盘 (同步降级)
        uv_mutex_unlock(&svc->buf_lock);
        _trigger_flush(svc);
        return -1;
    }
    uv_mutex_unlock(&svc->buf_lock);
    return 0;
}

int sqlite_svc_insert_at(sqlite_svc_t *svc, const PipeMsg *msg, uint64_t wall_ts_us) {
    if (!svc || !msg) return -1;
    _note_wall_us(svc, wall_ts_us);
    return _insert_impl(svc, msg, wall_ts_us, true);
}

int sqlite_svc_insert(sqlite_svc_t *svc, const PipeMsg *msg) {
    if (!svc || !msg) return -1;
    uint64_t wall_ts_us = _next_wall_us(svc);
    /* 零分配 SERIES 没有墙钟数组：insert() 的墙钟按 flush 时刻补采（见头文件）。 */
    bool store_wall = !(svc->active_buf && !svc->active_buf->wall_ts_us);
    return _insert_impl(svc, msg, wall_ts_us, store_wall);
}

int sqlite_svc_flush_sync(sqlite_svc_t *svc) {
    if (!svc || !svc->active_buf) return 0;
    int rc = 0;
    uv_mutex_lock(&svc->buf_lock);
    if (svc->active_buf->count > 0) {
        /* Flush active directly; never swap/overwrite flush_buf while the
         * async worker may still own it (including its failed-retry batch). */
        rc = _flush_batch_internal(svc, svc->db, svc->active_buf);
        if (rc == 0) svc->active_buf->count = 0;
    }
    uv_mutex_unlock(&svc->buf_lock);
    return rc;
}

int sqlite_svc_query(sqlite_svc_t *svc, uint64_t start_ts, uint64_t end_ts, sqlite_svc_query_cb cb,
                     void *user_data) {
    if (!svc || !cb) return -1;
    if (svc->active_buf && svc->active_buf->count > 0) {
        if (sqlite_svc_flush_sync(svc) != 0) return -1;
    }
    char sql[512];
    if (svc->config.strategy == STRATEGY_SHARDING) {
        char shard[64];
        _get_shard_table(start_ts, shard);
        snprintf(sql, sizeof(sql), "SELECT ts, tag_id, val, q FROM %s WHERE ts>=? AND ts<=?;",
                 shard);
    } else {
        strcpy(sql, "SELECT ts, tag_id, val, q FROM telemetry WHERE ts>=? AND ts<=?;");
    }
    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(svc->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_int64(stmt, 1, (sqlite3_int64)start_ts);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)end_ts);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        PipeMsg m = {.ts = (uint64_t)sqlite3_column_int64(stmt, 0),
                     .tag_id = (uint32_t)sqlite3_column_int(stmt, 1),
                     .payload = {.val = {.f = sqlite3_column_double(stmt, 2)}},
                     .quality = (uint8_t)sqlite3_column_int(stmt, 3),
                     .type = PIPEMSG_TYPE_SCALAR};
        if (cb(user_data, &m) != 0) break;
    }
    sqlite3_finalize(stmt);
    return 0;
}

static void _on_svc_timer_close(uv_handle_t *handle) {
    int *pending = (int *)handle->data;
    if (pending) {
        (*pending)--;
    }
}

void sqlite_svc_destroy(sqlite_svc_t *svc) {
    if (!svc) return;
    /* Refuse new exec work first, then drain in-flight threadpool tasks
     * below: their work callback dereferences svc->db on a pool thread, so
     * freeing svc/db first is a use-after-free that only shows under load
     * (teardown flaky, ASAN heap-use-after-free in _exec_work_cb). */
    atomic_store(&svc->destroying, true);

    int pending_closes = 0;

    if (!uv_is_closing((uv_handle_t *)&svc->gc_timer)) {
        uv_timer_stop(&svc->gc_timer);
        svc->gc_timer.data = &pending_closes;
        pending_closes++;
        uv_close((uv_handle_t *)&svc->gc_timer, _on_svc_timer_close);
    }

    if (svc->active_buf && !uv_is_closing((uv_handle_t *)&svc->flush_timer)) {
        uv_timer_stop(&svc->flush_timer);
        svc->flush_timer.data = &pending_closes;
        pending_closes++;
        uv_close((uv_handle_t *)&svc->flush_timer, _on_svc_timer_close);
    }
    while ((svc->gc_busy || svc->is_flushing || atomic_load(&svc->exec_in_flight) > 0) &&
           svc->loop) {
        uv_run(svc->loop, UV_RUN_ONCE);
    }
    if (svc->active_buf) {
        /* Retry buffer from a failed async flush first: dropping it here was
         * silent data loss on every graceful shutdown after an I/O error. */
        if (svc->flush_buf && svc->flush_buf->count > 0) {
            int rc = _flush_batch_internal(svc, svc->db, svc->flush_buf);
            if (rc != 0) {
                LOG_ERROR(LOG_CAT_CORE, "DB: final flush failed; %d row(s) lost",
                          svc->flush_buf->count);
            } else {
                svc->flush_buf->count = 0;
            }
        }
        if (svc->active_buf->count > 0) {
            int rc = _flush_batch_internal(svc, svc->db, svc->active_buf);
            if (rc != 0) {
                LOG_ERROR(LOG_CAT_CORE, "DB: final flush failed; %d row(s) lost",
                          svc->active_buf->count);
            } else {
                svc->active_buf->count = 0;
            }
        }
        if (svc->are_buffers_allocated && svc->batch_block) {
            free(svc->batch_block); /* 同时包含 active/flush 的 PipeMsg 与墙钟数组 */
            svc->batch_block = NULL;
        }
        uv_mutex_destroy(&svc->buf_lock);
        uv_mutex_destroy(&svc->shard_lock);
    }
    uv_mutex_destroy(&svc->gc_lock);

    while (pending_closes > 0 && svc->loop) {
        uv_run(svc->loop, UV_RUN_ONCE);
    }

    if (svc->flush_db) {
        sqlite3_close(svc->flush_db);
        svc->flush_db = NULL;
    }
    if (svc->db) sqlite3_close(svc->db);
    if (svc->is_allocated) {
        free(svc);
    }
}
