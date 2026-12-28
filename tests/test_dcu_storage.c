#include <cmocka.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "dcu_router.h"
#include "dcu_storage.h"

// 1. 验证双缓冲与批量事务落盘 (Flash 寿命保障)
static void test_storage_buffering(void** state) {
    (void)state;
    uv_loop_t* loop = uv_default_loop();
    dcu_storage_t storage;

    // 初始化 SQLite，并在内存中创建临时数据库以便单元测试快速收敛
    int ret = dcu_storage_init(&storage, loop, ":memory:");
    assert_int_equal(ret, 0);

    // 写入 5 条最新实时遥测数据
    dcu_storage_write_telemetry(&storage, "10000001", 1, OAD_VOLTAGE, 220.4);
    dcu_storage_write_telemetry(&storage, "10000001", 1, OAD_CURRENT, 5.02);
    dcu_storage_write_telemetry(&storage, "10000002", 2, OAD_VOLTAGE, 221.1);
    dcu_storage_write_telemetry(&storage, "10000002", 2, OAD_CURRENT, 4.98);
    dcu_storage_write_telemetry(&storage, "10000003", 3, OAD_VOLTAGE, 219.8);

    // 未进行 flush 刷写前，由于双缓冲保护，临时数据库中记录行数应当为 0
    sqlite3_stmt* stmt;
    ret = sqlite3_prepare_v2(storage.db, "SELECT count(*) FROM dcu_telemetry_latest", -1, &stmt,
                             NULL);
    assert_int_equal(ret, SQLITE_OK);
    ret = sqlite3_step(stmt);
    assert_int_equal(ret, SQLITE_ROW);
    int count = sqlite3_column_int(stmt, 0);
    assert_int_equal(count, 0);  // 缓冲起效，未落盘
    sqlite3_finalize(stmt);

    // 显式触发事务合并刷盘
    ret = dcu_storage_flush(&storage);
    assert_int_equal(ret, 0);

    // 刷盘后，数据应当以单个批量事务原子化存盘
    ret = sqlite3_prepare_v2(storage.db, "SELECT count(*) FROM dcu_telemetry_latest", -1, &stmt,
                             NULL);
    assert_int_equal(ret, SQLITE_OK);
    ret = sqlite3_step(stmt);
    assert_int_equal(ret, SQLITE_ROW);
    count = sqlite3_column_int(stmt, 0);
    assert_int_equal(count, 5);  // 5 条数据全部安全原子存盘
    sqlite3_finalize(stmt);

    dcu_storage_destroy(&storage);
}

// 2. 验证 Class 9 历史断面冻结数据时空快照写入与带 RSD 时间区间的高性能过滤查询
static void test_storage_freeze_rsd_query(void** state) {
    (void)state;
    uv_loop_t* loop = uv_default_loop();
    dcu_storage_t storage;

    dcu_storage_init(&storage, loop, ":memory:");

    // 模拟写入一系列日冻结数据快照 (OAD_DAILY_FREEZE)
    // 昨天 (时间戳 100000)，正向有功电量快照为 12543.10
    dcu_storage_write_freeze(&storage, "10000001", OAD_DAILY_FREEZE, 100000, OAD_ACTIVE_ENERGY,
                             12543.10);
    // 今天 (时间戳 200000)，正向有功电量快照为 12544.15
    dcu_storage_write_freeze(&storage, "10000001", OAD_DAILY_FREEZE, 200000, OAD_ACTIVE_ENERGY,
                             12544.15);
    // 明天 (时间戳 300000)，正向有功电量快照为 12545.20
    dcu_storage_write_freeze(&storage, "10000001", OAD_DAILY_FREEZE, 300000, OAD_ACTIVE_ENERGY,
                             12545.20);

    // 执行 RSD 范围段过滤检索 (模拟北向 GET-Request-Record，只查昨天到今天的区间：100000 到 250000)
    dcu_freeze_record_t results[10];
    uint16_t out_count = 0;

    int ret = dcu_storage_query_freeze(&storage, "10000001", OAD_DAILY_FREEZE, 100000, 250000,
                                       results, 10, &out_count);
    assert_int_equal(ret, 0);

    // 断言结果：应当只筛选出昨天和今天的 2 条记录，明天的被自动过滤
    assert_int_equal(out_count, 2);

    assert_string_equal(results[0].meter_address, "10000001");
    assert_int_equal(results[0].freeze_time, 100000);
    assert_int_equal(results[0].source_oad, OAD_ACTIVE_ENERGY);
    assert_double_equal(results[0].frozen_value, 12543.10, 0.01);

    assert_int_equal(results[1].freeze_time, 200000);
    assert_double_equal(results[1].frozen_value, 12544.15, 0.01);

    dcu_storage_destroy(&storage);
}

static int count_rows(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    int rows = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : -1;
    sqlite3_finalize(stmt);
    return rows;
}

/* Retention removes old history; the latest-value snapshot is never touched. */
static void test_storage_gc_retention(void** state) {
    (void)state;
    uv_loop_t* loop = uv_default_loop();
    dcu_storage_t storage;
    const char* path = "test_dcu_storage_retention.db";
    unlink(path);
    assert_int_equal(dcu_storage_init(&storage, loop, path), 0);

    sqlite3_exec(storage.db,
                 "INSERT INTO dcu_telemetry_history(timestamp,tag_id,value,device_id,quality) "
                 "VALUES(1,1,1.0,1,0),(2,2,2.0,1,0);"
                 "INSERT INTO dcu_telemetry_latest(meter_address,oad,value,updated_at) "
                 "VALUES('meter',1,9.0,1);",
                 NULL, NULL, NULL);

    dcu_storage_set_retention(&storage, 1, 0);
    assert_int_equal(dcu_storage_gc(&storage), 1);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history WHERE timestamp < 100;"),
                     0);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);

    dcu_storage_destroy(&storage);
    unlink(path);
}

/* Quota GC trims history but keeps at least one row and the latest snapshot. */
static uint64_t dcu_file_bytes(const char* path);

static void test_storage_gc_quota_keeps_last_row(void** state) {
    (void)state;
    uv_loop_t* loop = uv_default_loop();
    dcu_storage_t storage;
    const char* path = "test_dcu_storage_quota.db";
    unlink(path);
    assert_int_equal(dcu_storage_init(&storage, loop, path), 0);
    assert_int_equal(sqlite3_exec(storage.db,
                                  "INSERT INTO dcu_telemetry_latest(meter_address,oad,value,"
                                  "updated_at) VALUES('meter',1,9.0,1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_exec(storage.db,
                                  "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM "
                                  "cnt WHERE x<60000) "
                                  "INSERT INTO dcu_telemetry_history(timestamp,tag_id,value,device_id,quality) "
                                  "SELECT x,1,1.0,1,0 FROM cnt;",
                                  NULL, NULL, NULL),
                     SQLITE_OK);

    uint64_t before = dcu_file_bytes(path) + dcu_file_bytes("test_dcu_storage_quota.db-wal");
    dcu_storage_set_retention(&storage, 0, 1);
    assert_int_equal(dcu_storage_gc(&storage), 1);
    uint64_t after = dcu_file_bytes(path) + dcu_file_bytes("test_dcu_storage_quota.db-wal");
    assert_true(after < before);
    int rows = count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history;");
    assert_true(rows >= 1);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);

    dcu_storage_destroy(&storage);
    unlink(path);
    unlink("test_dcu_storage_quota.db-wal");
}

static uint64_t dcu_file_bytes(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 ? (uint64_t)st.st_size : 0;
}

/* Existing DBs created before the pragma must be VACUUMed once. */
static void test_storage_existing_db_enables_auto_vacuum(void** state) {
    (void)state;
    uv_loop_t* loop = uv_default_loop();
    dcu_storage_t storage;
    const char* path = "test_dcu_storage_existing.db";
    unlink(path);
    sqlite3* raw = NULL;
    assert_int_equal(sqlite3_open(path, &raw), SQLITE_OK);
    assert_int_equal(sqlite3_exec(raw, "CREATE TABLE seed(x); INSERT INTO seed VALUES(1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    sqlite3_close(raw);
    assert_int_equal(dcu_storage_init(&storage, loop, path), 0);
    sqlite3_stmt* stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(storage.db, "PRAGMA auto_vacuum;", -1, &stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int(stmt, 0), 2);
    sqlite3_finalize(stmt);
    dcu_storage_destroy(&storage);
    unlink(path);
}

static void test_flush_failure_rolls_back_and_keeps_cache(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    dcu_storage_t storage;
    assert_int_equal(dcu_storage_init(&storage, &loop, ":memory:"), 0);
    assert_int_equal(sqlite3_exec(storage.db,
                                  "CREATE TRIGGER block_hist BEFORE INSERT ON dcu_telemetry_history "
                                  "BEGIN SELECT RAISE(ABORT, 'inject'); END;",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(dcu_storage_write_telemetry(&storage, "10000001", 1, OAD_VOLTAGE, 220.4), 0);
    assert_int_equal(storage.cache_count, 1);
    int rc = dcu_storage_flush(&storage);
    assert_true(rc < 0);
    assert_int_equal(storage.cache_count, 1);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_latest;"), 0);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history;"), 0);

    assert_int_equal(sqlite3_exec(storage.db, "DROP TRIGGER block_hist;", NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(dcu_storage_flush(&storage), 0);
    assert_int_equal(storage.cache_count, 0);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history;"), 1);
    dcu_storage_destroy(&storage);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

static void test_write_telemetry_propagates_flush_error(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    dcu_storage_t storage;
    assert_int_equal(dcu_storage_init(&storage, &loop, ":memory:"), 0);
    assert_int_equal(sqlite3_exec(storage.db,
                                  "CREATE TRIGGER block_hist BEFORE INSERT ON dcu_telemetry_history "
                                  "BEGIN SELECT RAISE(ABORT, 'inject'); END;",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    for (int i = 0; i < STORAGE_CACHE_MAX; i++) {
        int rc = dcu_storage_write_telemetry(&storage, "10000001", 1, OAD_VOLTAGE, 220.0 + i);
        if (i + 1 < STORAGE_CACHE_MAX) assert_int_equal(rc, 0);
        else assert_true(rc < 0); /* cache full flush failed: caller sees the error */
    }
    assert_int_equal(storage.cache_count, STORAGE_CACHE_MAX);
    assert_true(dcu_storage_write_telemetry(&storage, "10000001", 1, OAD_VOLTAGE, 99.0) < 0);
    assert_int_equal(storage.cache_count, STORAGE_CACHE_MAX);

    assert_int_equal(sqlite3_exec(storage.db, "DROP TRIGGER block_hist;", NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(dcu_storage_flush(&storage), 0);
    assert_int_equal(storage.cache_count, 0);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history;"),
                     STORAGE_CACHE_MAX);
    dcu_storage_destroy(&storage);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

static void test_trim_freeze_reuses_statement(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    dcu_storage_t storage;
    assert_int_equal(dcu_storage_init(&storage, &loop, ":memory:"), 0);
    assert_non_null(storage.stmt_trim_freeze);
    for (uint64_t t = 100; t <= 500; t += 100) {
        assert_int_equal(dcu_storage_write_freeze(&storage, "10000001", OAD_DAILY_FREEZE, t,
                                                  OAD_ACTIVE_ENERGY, (double)t),
                         0);
    }
    assert_int_equal(dcu_storage_trim_freeze(&storage, "10000001", OAD_DAILY_FREEZE,
                                             OAD_ACTIVE_ENERGY, 2),
                     0);
    dcu_freeze_record_t recs[8];
    uint16_t n = 0;
    assert_int_equal(dcu_storage_query_freeze(&storage, "10000001", OAD_DAILY_FREEZE, 0, 1000,
                                              recs, 8, &n),
                     0);
    assert_int_equal(n, 2);
    assert_int_equal(recs[0].freeze_time, 400);
    assert_int_equal(recs[1].freeze_time, 500);

    assert_int_equal(dcu_storage_trim_freeze(&storage, "10000001", OAD_DAILY_FREEZE,
                                             OAD_ACTIVE_ENERGY, 1),
                     0);
    n = 0;
    assert_int_equal(dcu_storage_query_freeze(&storage, "10000001", OAD_DAILY_FREEZE, 0, 1000,
                                              recs, 8, &n),
                     0);
    assert_int_equal(n, 1);
    assert_int_equal(recs[0].freeze_time, 500);
    dcu_storage_destroy(&storage);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

static void test_storage_async_gc_and_destroy_drain(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    dcu_storage_t storage;
    const char* path = "test_dcu_storage_async.db";
    unlink(path);
    unlink("test_dcu_storage_async.db-wal");
    unlink("test_dcu_storage_async.db-shm");
    assert_int_equal(dcu_storage_init(&storage, &loop, path), 0);
    assert_int_equal(sqlite3_exec(storage.db,
                                  "INSERT INTO dcu_telemetry_history(timestamp,tag_id,value,device_id,quality) "
                                  "VALUES(1,1,1.0,1,0),(2,2,2.0,1,0);"
                                  "INSERT INTO dcu_telemetry_latest(meter_address,oad,value,"
                                  "updated_at) VALUES('meter',1,9.0,1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    dcu_storage_set_retention(&storage, 1, 0);
    assert_int_equal(dcu_storage_gc_async(&storage), 1);
    assert_true(storage.gc_in_flight);
    assert_int_equal(dcu_storage_gc_async(&storage), 0); /* overlap is skipped */
    while (storage.gc_in_flight) uv_run(&loop, UV_RUN_ONCE);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history WHERE timestamp < 100;"),
                     0);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);
    dcu_storage_destroy(&storage);
    while (uv_loop_alive(&loop)) uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    unlink(path);
    unlink("test_dcu_storage_async.db-wal");
    unlink("test_dcu_storage_async.db-shm");

    /* Destroy detaches an in-flight worker instead of pumping storage->loop. */
    assert_int_equal(uv_loop_init(&loop), 0);
    const char* drain_path = "test_dcu_storage_drain.db";
    unlink(drain_path);
    unlink("test_dcu_storage_drain.db-wal");
    unlink("test_dcu_storage_drain.db-shm");
    dcu_storage_t draining;
    assert_int_equal(dcu_storage_init(&draining, &loop, drain_path), 0);
    assert_int_equal(sqlite3_exec(draining.db,
                                  "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM "
                                  "cnt WHERE x<5000) "
                                  "INSERT INTO dcu_telemetry_history(timestamp,tag_id,value,device_id,quality) "
                                  "SELECT x,1,1.0,1,0 FROM cnt;"
                                  "INSERT INTO dcu_telemetry_latest(meter_address,oad,value,"
                                  "updated_at) VALUES('meter',1,9.0,1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    dcu_storage_set_retention(&draining, 1, 0);
    assert_int_equal(dcu_storage_gc_async(&draining), 1);
    dcu_storage_destroy(&draining);
    assert_false(draining.gc_in_flight);
    while (uv_loop_alive(&loop)) uv_run(&loop, UV_RUN_ONCE);
    assert_int_equal(uv_loop_close(&loop), 0);
    sqlite3* verify = NULL;
    assert_int_equal(sqlite3_open_v2(drain_path, &verify, SQLITE_OPEN_READWRITE, NULL),
                     SQLITE_OK);
    assert_true(count_rows(verify, "SELECT count(*) FROM dcu_telemetry_history;") <= 5000);
    assert_int_equal(count_rows(verify, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);
    sqlite3_close(verify);
    unlink(drain_path);
    unlink("test_dcu_storage_drain.db-wal");
    unlink("test_dcu_storage_drain.db-shm");
}

static void _idle_fired_cb(uv_idle_t* handle) {
    int* fired = (int*)handle->data;
    if (fired) (*fired)++;
}

static void test_storage_destroy_detaches_inflight_gc(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    const char* path = "test_dcu_storage_detach.db";
    unlink(path);
    unlink("test_dcu_storage_detach.db-wal");
    unlink("test_dcu_storage_detach.db-shm");
    dcu_storage_t* draining = calloc(1, sizeof(*draining));
    assert_non_null(draining);
    assert_int_equal(dcu_storage_init(draining, &loop, path), 0);
    assert_int_equal(sqlite3_exec(draining->db,
                                  "WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM "
                                  "cnt WHERE x<20000) "
                                  "INSERT INTO dcu_telemetry_history(timestamp,tag_id,value,device_id,quality) "
                                  "SELECT x,1,1.0,1,0 FROM cnt;"
                                  "INSERT INTO dcu_telemetry_latest(meter_address,oad,value,"
                                  "updated_at) VALUES('meter',1,9.0,1);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    sqlite3* blocker = NULL;
    assert_int_equal(sqlite3_open_v2(path, &blocker, SQLITE_OPEN_READWRITE, NULL), SQLITE_OK);
    assert_int_equal(sqlite3_busy_timeout(blocker, 5000), SQLITE_OK);
    assert_int_equal(sqlite3_exec(blocker, "BEGIN IMMEDIATE;", NULL, NULL, NULL), SQLITE_OK);
    dcu_storage_set_retention(draining, 1, 0);
    assert_int_equal(dcu_storage_gc_async(draining), 1);
    assert_true(draining->gc_in_flight);
    /* Let the worker enter SQLite and block on the external writer lock. */
    usleep(100 * 1000);

    int idle_fired = 0;
    uv_idle_t* idle = calloc(1, sizeof(*idle));
    assert_non_null(idle);
    assert_int_equal(uv_idle_init(&loop, idle), 0);
    idle->data = &idle_fired;
    assert_int_equal(uv_idle_start(idle, _idle_fired_cb), 0);

    dcu_storage_destroy(draining);
    assert_false(draining->gc_in_flight);
    assert_int_equal(idle_fired, 0); /* destroy must not pump loop */
    assert_int_equal(uv_idle_stop(idle), 0);
    uv_close((uv_handle_t*)idle, NULL);
    /* Process only timer/idle close callbacks while the worker is still blocked. */
    for (int i = 0; i < 4; i++) uv_run(&loop, UV_RUN_NOWAIT);
    free(draining);
    /* Release the writer lock; the worker wakes, observes cancel, and _gc_after
     * runs for the detached job after storage was freed. */
    assert_int_equal(sqlite3_exec(blocker, "ROLLBACK;", NULL, NULL, NULL), SQLITE_OK);
    sqlite3_close(blocker);
    while (uv_loop_alive(&loop)) uv_run(&loop, UV_RUN_ONCE);
    assert_int_equal(uv_loop_close(&loop), 0);
    free(idle);
    sqlite3* verify = NULL;
    assert_int_equal(sqlite3_open_v2(path, &verify, SQLITE_OPEN_READWRITE, NULL), SQLITE_OK);
    assert_int_equal(count_rows(verify, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);
    assert_true(count_rows(verify, "SELECT count(*) FROM dcu_telemetry_history;") <= 20000);
    sqlite3_close(verify);
    unlink(path);
    unlink("test_dcu_storage_detach.db-wal");
    unlink("test_dcu_storage_detach.db-shm");
}

static void test_storage_async_gc_missing_db_does_not_create(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    const char* path = "test_dcu_storage_unlinked.db";
    unlink(path);
    unlink("test_dcu_storage_unlinked.db-wal");
    unlink("test_dcu_storage_unlinked.db-shm");
    dcu_storage_t storage;
    assert_int_equal(dcu_storage_init(&storage, &loop, path), 0);
    assert_int_equal(access(path, F_OK), 0);
    assert_int_equal(unlink(path), 0);
    dcu_storage_set_retention(&storage, 1, 0);
    assert_int_equal(dcu_storage_gc_async(&storage), 1);
    while (storage.gc_in_flight) uv_run(&loop, UV_RUN_ONCE);
    assert_int_equal(access(path, F_OK), -1); /* open_v2 must not create a 0-byte DB */
    dcu_storage_destroy(&storage);
    while (uv_loop_alive(&loop)) uv_run(&loop, UV_RUN_ONCE);
    uv_loop_close(&loop);
    unlink(path);
    unlink("test_dcu_storage_unlinked.db-wal");
    unlink("test_dcu_storage_unlinked.db-shm");
}

static void test_storage_async_gc_skips_memory_db(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    dcu_storage_t storage;
    assert_int_equal(dcu_storage_init(&storage, &loop, ":memory:"), 0);
    assert_int_equal(sqlite3_exec(storage.db,
                                  "INSERT INTO dcu_telemetry_history(timestamp,tag_id,value,device_id,quality) "
                                  "VALUES(1,1,1.0,1,0),(2,2,2.0,1,0);",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    dcu_storage_set_retention(&storage, 1, 0);
    assert_int_equal(dcu_storage_gc_async(&storage), 0);
    assert_false(storage.gc_in_flight);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history;"), 2);
    dcu_storage_destroy(&storage);
    while (uv_loop_alive(&loop)) uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
}

/* The product DB also carries sqlite_service's SnF telemetry table
 * (wall_ts_us key, migration v18 DROP-recreates it). DCU history must not
 * share that name: flush used to roll back whole batches and
 * dcu_telemetry_latest stayed empty (acceptance dcu-acceptance red). */
static void test_storage_coexists_with_snf_telemetry(void** state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    const char* path = "test_dcu_storage_snf_coexist.db";
    unlink(path);
    sqlite3* raw = NULL;
    assert_int_equal(sqlite3_open(path, &raw), SQLITE_OK);
    assert_int_equal(sqlite3_exec(raw,
                                  "CREATE TABLE telemetry (wall_ts_us INTEGER NOT NULL, "
                                  "tag_id INT NOT NULL, ts INT, val REAL, q INT, "
                                  "synced INT DEFAULT 0, fail_count INT NOT NULL DEFAULT 0, "
                                  "PRIMARY KEY(wall_ts_us, tag_id)) WITHOUT ROWID;",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    sqlite3_close(raw);
    dcu_storage_t storage;
    assert_int_equal(dcu_storage_init(&storage, &loop, path), 0);
    assert_int_equal(dcu_storage_write_telemetry(&storage, "10000001", 1, OAD_VOLTAGE, 220.4), 0);
    assert_int_equal(dcu_storage_flush(&storage), 0);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_latest;"), 1);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM dcu_telemetry_history;"), 1);
    assert_int_equal(count_rows(storage.db, "SELECT count(*) FROM telemetry;"), 0);
    dcu_storage_destroy(&storage);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    unlink(path);
    unlink("test_dcu_storage_snf_coexist.db-wal");
    unlink("test_dcu_storage_snf_coexist.db-shm");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_storage_buffering),
        cmocka_unit_test(test_storage_freeze_rsd_query),
        cmocka_unit_test(test_storage_gc_retention),
        cmocka_unit_test(test_storage_gc_quota_keeps_last_row),
        cmocka_unit_test(test_storage_existing_db_enables_auto_vacuum),
        cmocka_unit_test(test_flush_failure_rolls_back_and_keeps_cache),
        cmocka_unit_test(test_write_telemetry_propagates_flush_error),
        cmocka_unit_test(test_trim_freeze_reuses_statement),
        cmocka_unit_test(test_storage_async_gc_and_destroy_drain),
        cmocka_unit_test(test_storage_destroy_detaches_inflight_gc),
        cmocka_unit_test(test_storage_async_gc_missing_db_does_not_create),
        cmocka_unit_test(test_storage_async_gc_skips_memory_db),
        cmocka_unit_test(test_storage_coexists_with_snf_telemetry),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
