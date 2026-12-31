#include <cmocka.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>
#include <sys/stat.h>

#include "sqlite_service.h"
#include "../infra/storage/edge_infra_storage/sqlite_service_internal.h"

// --- 辅助工具 ---

static int get_user_version(sqlite3* db) {
    sqlite3_stmt* stmt;
    int ver = 0;
    sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &stmt, NULL);
    if (sqlite3_step(stmt) == SQLITE_ROW) ver = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return ver;
}

/* 分表名按墙钟月份生成；汇总所有 telemetry_YYYYMM 行数，避免测试依赖当前月份。 */
static int count_all_shard_rows(sqlite3* raw) {
    sqlite3_stmt* stmt = NULL;
    int total = 0;
    if (sqlite3_prepare_v2(raw,
                           "SELECT name FROM sqlite_master WHERE type='table' AND "
                           "name GLOB 'telemetry_[0-9][0-9][0-9][0-9][0-9][0-9]';",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return 0;
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char* name = (const char*)sqlite3_column_text(stmt, 0);
        if (!name) continue;
        char sql[128];
        snprintf(sql, sizeof(sql), "SELECT count(*) FROM \"%s\";", name);
        sqlite3_stmt* count_stmt = NULL;
        if (sqlite3_prepare_v2(raw, sql, -1, &count_stmt, NULL) == SQLITE_OK &&
            sqlite3_step(count_stmt) == SQLITE_ROW) {
            total += sqlite3_column_int(count_stmt, 0);
        }
        sqlite3_finalize(count_stmt);
    }
    sqlite3_finalize(stmt);
    return total;
}

static void on_walk_close(uv_handle_t* handle, void* arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

// --- Lifecycle ---

static int setup(void** state) {
    uv_loop_t* loop = malloc(sizeof(uv_loop_t));
    uv_loop_init(loop);
    *state = loop;
    return 0;
}

static int teardown(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    uv_walk(loop, on_walk_close, NULL);
    while (uv_loop_close(loop) == UV_EBUSY) uv_run(loop, UV_RUN_ONCE);
    free(loop);
    return 0;
}

// --- 1. 测试：生命周期与策略初始化 (Cover: create, destroy, get_db_handle) ---
static void test_lifecycle_and_strategies(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_lifecycle.db";
    unlink(db_path);

    // 测试 LITE 策略
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    assert_non_null(sqlite_svc_get_db_handle(svc));
    sqlite_svc_destroy(svc);

    // 测试 SHARDING 策略
    cfg.strategy = STRATEGY_SHARDING;
    cfg.batch_size = 10;
    cfg.flush_interval_ms = 100;
    svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    sqlite_svc_destroy(svc);

    unlink(db_path);
}

// --- 2. 测试：时序数据插入与查询 (Cover: insert, query) ---
static int _query_row_count = 0;
static int _query_cb(void* user_data, PipeMsg* msg) {
    (void)user_data;
    assert_int_equal(msg->tag_id, 1001);
    _query_row_count++;
    return 0;
}

static void test_insert_and_query(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_data.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);

    uint64_t now = 1704240000000ULL;
    PipeMsg m = {.ts = now, .tag_id = 1001, .quality = 0, .type = PIPEMSG_TYPE_SCALAR};
    m.payload.val.f = 220.5;

    // 插入
    assert_int_equal(sqlite_svc_insert(svc, &m), 0);

    // 查询
    _query_row_count = 0;
    assert_int_equal(sqlite_svc_query(svc, now - 1000, now + 1000, _query_cb, NULL), 0);
    assert_int_equal(_query_row_count, 1);

    sqlite_svc_destroy(svc);
    unlink(db_path);
}

// --- 3. 测试：事务控制 (Cover: begin_trans, commit_trans) ---
static void test_transactions(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    sqlite_config_t cfg = {.strategy = STRATEGY_TRANSACTION, .db_path = ":memory:"};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);

    assert_int_equal(sqlite_svc_begin_trans(svc), 0);
    // 模拟一些操作...
    assert_int_equal(sqlite_svc_commit_trans(svc), 0);

    sqlite_svc_destroy(svc);
}

static void test_flush_worker_persists(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_flush_worker.db";
    unlink(db_path);

    sqlite_config_t cfg = {
        .strategy = STRATEGY_SHARDING, .db_path = db_path, .flush_interval_ms = 50};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);

    uint64_t now = 1704240000000ULL;
    for (int i = 0; i < 2; i++) {
        PipeMsg msg = {.ts = now + (uint64_t)i, .tag_id = 1001, .quality = 0,
                       .type = PIPEMSG_TYPE_SCALAR};
        msg.payload.val.f = 1.0f + (float)i;
        assert_int_equal(sqlite_svc_insert(svc, &msg), 0);
    }

    int rows = 0;
    /* Drive the loop until the async flush worker has been queued and its
     * after-work callback cleared is_flushing; only then open a raw read
     * connection so we never read the WAL index concurrently with the worker
     * (SQLite's cross-connection WAL locking is not TSAN-visible). */
    bool flush_started = false;
    bool flush_done = false;
    for (int i = 0; i < 100 && !flush_done; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        if (svc->is_flushing) flush_started = true;
        if (flush_started && !svc->is_flushing) flush_done = true;
        usleep(10000);
    }
    assert_true(flush_started);
    assert_true(flush_done);
    assert_int_equal(svc->last_flush_rc, 0);
    sqlite3* raw = NULL;
    if (sqlite3_open(db_path, &raw) == SQLITE_OK) {
        rows = count_all_shard_rows(raw);
        sqlite3_close(raw);
    }
    assert_int_equal(rows, 2);

    sqlite_svc_destroy(svc);
    unlink(db_path);
}

static int _async_exec_done = 0;
static void _async_exec_cb(void* user_data, int status, char** errmsg) {
    (void)user_data;
    (void)errmsg;
    assert_int_equal(status, SQLITE_OK);
    _async_exec_done = 1;
}

static void test_async_exec(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = ":memory:"};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);

    _async_exec_done = 0;
    sqlite_svc_exec(svc, "CREATE TABLE async_test (id INT);", _async_exec_cb, NULL);

    // 驱动 Loop 直到回调执行
    for (int i = 0; i < 50 && !_async_exec_done; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(10000);
    }
    assert_int_equal(_async_exec_done, 1);

    sqlite_svc_destroy(svc);
}

// --- 5. 测试：BLOB 参数持久化 (Cover: set_param, get_param) ---
static void test_param_blob_persistence(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = ":memory:"};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);

    // 测试结构体存储
    struct {
        int a;
        float b;
    } my_cfg = {42, 3.14f}, out_cfg = {0};
    assert_int_equal(sqlite_svc_set_param(svc, "UNIT_TEST", 9001, &my_cfg, sizeof(my_cfg)), 0);
    assert_int_equal(sqlite_svc_get_param(svc, "UNIT_TEST", 9001, &out_cfg, sizeof(out_cfg)),
                     sizeof(my_cfg));
    assert_int_equal(out_cfg.a, 42);
    assert_float_equal(out_cfg.b, 3.14f, 0.001);

    sqlite_svc_destroy(svc);
}

// --- 6. 测试：模式自动迁移 (Cover: Migration V1-V4) ---
static void test_migration_logic(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_mig.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);

    sqlite3* db = sqlite_svc_get_db_handle(svc);
    assert_int_equal(get_user_version(db), 24); // 最新版本 (V24: ADR-0025 snf_quarantine)

    sqlite_svc_destroy(svc);
    unlink(db_path);
}

static int shard_count(sqlite3* db) {
    sqlite3_stmt* stmt = NULL;
    int count = 0;
    if (sqlite3_prepare_v2(db,
                           "SELECT count(*) FROM sqlite_master WHERE type='table' AND "
                           "name GLOB 'telemetry_[0-9]*';",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return count;
}

static int table_exists(sqlite3* db, const char* name) {
    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?;", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return 0;
    }
    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    int exists = sqlite3_step(stmt) == SQLITE_ROW;
    sqlite3_finalize(stmt);
    return exists;
}

static void inflate_db(sqlite3* db) {
    assert_int_equal(sqlite3_exec(db, "PRAGMA wal_autocheckpoint=0;", NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_exec(db,
                                  "CREATE TABLE IF NOT EXISTS gc_bloat(x);"
                                  "INSERT INTO gc_bloat VALUES(zeroblob(2097152));",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
}

static uint64_t path_bytes(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
}

/* A quota over the main DB alone passes while the WAL fills the disk. */
static void test_gc_measures_main_db_plus_wal(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_gc_wal.db";
    const char* wal_path = "test_gc_wal.db-wal";
    unlink(db_path);
    unlink(wal_path);

    sqlite_config_t cfg = {
        .strategy = STRATEGY_LITE, .db_path = db_path, .max_db_size_mb = 1};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    sqlite3* db = sqlite_svc_get_db_handle(svc);
    inflate_db(db);

    uint64_t main_bytes = path_bytes(db_path);
    uint64_t total = main_bytes + path_bytes(wal_path);
    assert_true(total > 1024u * 1024u);
    assert_true(main_bytes < 1024u * 1024u);

    assert_int_equal(sqlite3_exec(db,
                                  "INSERT INTO telemetry(wall_ts_us, tag_id, ts, val, q) "
                                  "VALUES(1, 1, 1, 1.0, 0);"
                                  "INSERT INTO telemetry(wall_ts_us, tag_id, ts, val, q) "
                                  "VALUES(2, 1, 2, 2.0, 0);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite_svc_gc_now(svc), 1);

    sqlite_svc_destroy(svc);
    unlink(db_path);
    unlink(wal_path);
}

/* The active single shard is the last copy of history: never DROP it. */
static void test_gc_never_drops_sole_shard(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_gc_sole.db";
    const char* wal_path = "test_gc_sole.db-wal";
    unlink(db_path);
    unlink(wal_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_SHARDING,
                           .db_path = db_path,
                           .batch_size = 10,
                           .flush_interval_ms = 100,
                           .max_db_size_mb = 1};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    uint64_t now = 1704240000000ULL;
    PipeMsg msg = {.ts = now, .tag_id = 1001, .quality = 0, .type = PIPEMSG_TYPE_SCALAR};
    msg.payload.val.f = 1.0f;
    assert_int_equal(sqlite_svc_insert(svc, &msg), 0);
    assert_int_equal(sqlite_svc_flush_sync(svc), 0);

    sqlite3* db = sqlite_svc_get_db_handle(svc);
    assert_int_equal(shard_count(db), 1);
    char sole[64];
    sqlite3_stmt* stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(db,
                                        "SELECT name FROM sqlite_master WHERE type='table' AND "
                                        "name GLOB 'telemetry_[0-9]*';",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    snprintf(sole, sizeof(sole), "%s", (const char*)sqlite3_column_text(stmt, 0));
    sqlite3_finalize(stmt);

    inflate_db(db);
    assert_true(path_bytes(db_path) + path_bytes(wal_path) > 1024u * 1024u);
    assert_int_equal(sqlite_svc_gc_now(svc), 0);
    assert_int_equal(table_exists(db, sole), 1);

    sqlite_svc_destroy(svc);
    unlink(db_path);
    unlink(wal_path);
}

static void test_gc_drops_only_oldest_non_active_shard(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_gc_two.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_SHARDING,
                           .db_path = db_path,
                           .batch_size = 10,
                           .flush_interval_ms = 100,
                           .max_db_size_mb = 1};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    uint64_t now = 1704240000000ULL;
    PipeMsg msg = {.ts = now, .tag_id = 1001, .quality = 0, .type = PIPEMSG_TYPE_SCALAR};
    msg.payload.val.f = 1.0f;
    assert_int_equal(sqlite_svc_insert(svc, &msg), 0);
    assert_int_equal(sqlite_svc_flush_sync(svc), 0);

    sqlite3* db = sqlite_svc_get_db_handle(svc);
    assert_int_equal(shard_count(db), 1);
    assert_int_equal(sqlite3_exec(db,
                                  "CREATE TABLE telemetry_200001(ts INTEGER, tag_id INTEGER, "
                                  "val REAL, q INTEGER, wall_ts_us INTEGER);"
                                  "INSERT INTO telemetry_200001 VALUES(1, 1, 1.0, 0, 1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(shard_count(db), 2);
    inflate_db(db);
    assert_int_equal(sqlite_svc_gc_now(svc), 1);
    assert_int_equal(table_exists(db, "telemetry_200001"), 0);
    assert_int_equal(shard_count(db), 1);

    sqlite_svc_destroy(svc);
    unlink(db_path);
}

static void test_gc_auto_vacuum_enabled(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_gc_vacuum.db";
    unlink(db_path);
    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    sqlite3_stmt* stmt = NULL;
    sqlite3* db = sqlite_svc_get_db_handle(svc);
    assert_int_equal(sqlite3_prepare_v2(db, "PRAGMA auto_vacuum;", -1, &stmt, NULL), SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int(stmt, 0), 2); /* INCREMENTAL */
    sqlite3_finalize(stmt);
    sqlite_svc_destroy(svc);
    unlink(db_path);
}

/* Existing DBs were created before auto_vacuum; the constructor must VACUUM
 * once so incremental_vacuum can actually reclaim GC space. */
static int count_rows_path(const char* db_path, const char* sql) {
    sqlite3* db = NULL;
    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -1;
    }
    sqlite3_busy_timeout(db, 5000);
    sqlite3_stmt* stmt = NULL;
    int rows = -1;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        rows = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return rows;
}

static int count_telemetry_live(sqlite3* db) {
    sqlite3_stmt* stmt = NULL;
    int rows = -1;
    if (sqlite3_prepare_v2(db, "SELECT count(*) FROM telemetry;", -1, &stmt, NULL) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        rows = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return rows;
}

/* flush_sync must not overwrite the async retry batch pointer; destroy must
 * flush both active_buf and a non-empty flush_buf left by a failed worker. */
static void test_flush_sync_preserves_failed_async_batch(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_flush_sync_retry.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_SERIES,
                           .db_path = db_path,
                           .batch_size = 2,
                           .flush_interval_ms = 1000000};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    sqlite3* db = (sqlite3*)sqlite_svc_get_db_handle(svc);
    assert_int_equal(sqlite3_exec(db,
                                  "CREATE TRIGGER block_insert BEFORE INSERT ON telemetry "
                                  "BEGIN SELECT RAISE(ABORT, 'inject'); END;",
                                  NULL, NULL, NULL),
                     SQLITE_OK);

    PipeMsg m = {.ts = 1, .tag_id = 1001, .type = PIPEMSG_TYPE_SCALAR};
    m.payload.val.f = 1.0;
    assert_int_equal(sqlite_svc_insert(svc, &m), 0);
    m.ts = 2;
    m.payload.val.f = 2.0;
    assert_int_equal(sqlite_svc_insert(svc, &m), 0);
    m.ts = 3;
    assert_int_equal(sqlite_svc_insert(svc, &m), -1); /* buffer full -> async flush fails */
    for (int i = 0; i < 100; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
    assert_int_equal(sqlite3_exec(db, "DROP TRIGGER block_insert;", NULL, NULL, NULL),
                     SQLITE_OK);

    m.ts = 4;
    m.payload.val.f = 4.0;
    assert_int_equal(sqlite_svc_insert(svc, &m), 0);
    assert_int_equal(sqlite_svc_flush_sync(svc), 0);
    assert_int_equal(count_rows_path(db_path, "SELECT count(*) FROM telemetry;"), 1);

    m.ts = 5;
    m.payload.val.f = 5.0;
    assert_int_equal(sqlite_svc_insert(svc, &m), 0);
    sqlite_svc_destroy(svc);
    assert_int_equal(count_rows_path(db_path, "SELECT count(*) FROM telemetry;"), 4);
    unlink(db_path);
}

/* GC timer path runs in the uv worker pool; the observable quota behavior is
 * unchanged, and destroy waits for an in-flight worker before freeing. */
static void test_gc_async_trims_and_destroy_waits(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_gc_async.db";
    unlink(db_path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path, .max_db_size_mb = 1};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    sqlite3* db = (sqlite3*)sqlite_svc_get_db_handle(svc);
    inflate_db(db);
    for (int i = 0; i < 10; i++) {
        char sql[160];
        snprintf(sql, sizeof(sql),
                 "INSERT INTO telemetry(wall_ts_us, tag_id, ts, val, q) VALUES(%d, 1, %d, 1.0, 0);",
                 i + 1, i + 1);
        assert_int_equal(sqlite3_exec(db, sql, NULL, NULL, NULL), SQLITE_OK);
    }
    assert_int_equal(count_telemetry_live(db), 10);
    assert_int_equal(sqlite_svc_gc_async(svc), 0);
    /* Wait for the async GC worker to finish before touching the main
     * connection: concurrent cross-connection WAL reads/writes are safe under
     * SQLite's cross-process locking but not visible to TSAN. */
    for (int i = 0; i < 300 && svc->gc_busy; i++) {
        uv_run(loop, UV_RUN_NOWAIT);
        usleep(2000);
    }
    assert_false(svc->gc_busy);
    int rows = count_telemetry_live(db);
    assert_int_equal(rows, 9);

    /* Schedule another worker and destroy immediately: destroy must wait. */
    assert_int_equal(sqlite_svc_gc_async(svc), 0);
    sqlite_svc_destroy(svc);
    unlink(db_path);
}

static void test_gc_existing_db_enables_auto_vacuum(void** state) {
    uv_loop_t* loop = (uv_loop_t*)*state;
    const char* db_path = "test_gc_existing.db";
    unlink(db_path);
    sqlite3* raw = NULL;
    assert_int_equal(sqlite3_open(db_path, &raw), SQLITE_OK);
    assert_int_equal(sqlite3_exec(raw, "CREATE TABLE seed(x); INSERT INTO seed VALUES(1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    sqlite3_close(raw);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = db_path};
    sqlite_svc_t* svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    sqlite3* db = sqlite_svc_get_db_handle(svc);
    sqlite3_stmt* stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(db, "PRAGMA auto_vacuum;", -1, &stmt, NULL), SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int(stmt, 0), 2);
    sqlite3_finalize(stmt);
    sqlite_svc_destroy(svc);
    unlink(db_path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_lifecycle_and_strategies, setup, teardown),
        cmocka_unit_test_setup_teardown(test_insert_and_query, setup, teardown),
        cmocka_unit_test_setup_teardown(test_transactions, setup, teardown),
        cmocka_unit_test_setup_teardown(test_flush_worker_persists, setup, teardown),
        cmocka_unit_test_setup_teardown(test_async_exec, setup, teardown),
        cmocka_unit_test_setup_teardown(test_param_blob_persistence, setup, teardown),
        cmocka_unit_test_setup_teardown(test_migration_logic, setup, teardown),
        cmocka_unit_test_setup_teardown(test_gc_measures_main_db_plus_wal, setup, teardown),
        cmocka_unit_test_setup_teardown(test_gc_never_drops_sole_shard, setup, teardown),
        cmocka_unit_test_setup_teardown(test_gc_drops_only_oldest_non_active_shard, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_gc_auto_vacuum_enabled, setup, teardown),
        cmocka_unit_test_setup_teardown(test_gc_existing_db_enables_auto_vacuum, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_flush_sync_preserves_failed_async_batch, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_gc_async_trims_and_destroy_waits, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
