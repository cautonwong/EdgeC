/**
 * @file test_snf_quarantine.c
 * @brief ADR-0025 验收：1 条毒丸 + 1,000 条正常遥测，毒丸 3 次失败后
 * 迁入 snf_quarantine，正常数据 100% 送达（本地模拟发布回调）；
 * 另验永久错误立即隔离、_archive_backfill 令牌桶限速与 retry/purge。
 */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "snf_archive_backfill.h"
#include "snf_manager.h"
#include "snf_sqlite_adapter.h"
#include "sqlite_service.h"

#define POISON_TAG 999u
#define NORMAL_TAG 42u

static int g_delivered;
static int g_poison_attempts;
static int g_poison_rc; /* 毒丸发布返回码：-1 一般失败 / SNF_PUBLISH_ERR_PERMANENT */
static int g_target_delivered;
static uv_timer_t g_watchdog;
static uv_timer_t g_deadline;

static int mock_publish(void *ud, const PipeMsg *msg, uint64_t wall_ts_us) {
    (void)ud;
    (void)wall_ts_us;
    if (msg->tag_id == POISON_TAG) {
        g_poison_attempts++;
        return g_poison_rc;
    }
    g_delivered++;
    return 0;
}

static void on_watchdog(uv_timer_t *handle) {
    if (g_delivered >= g_target_delivered) {
        uv_timer_stop(handle);
        uv_close((uv_handle_t *)handle, NULL);
        uv_stop(handle->loop); /* 管理器同步定时器是 repeat 的，不停 loop 永不返回 */
    }
}

static void on_deadline(uv_timer_t *handle) {
    uv_timer_stop(&g_watchdog);
    if (!uv_is_closing((uv_handle_t *)&g_watchdog))
        uv_close((uv_handle_t *)&g_watchdog, NULL);
    uv_close((uv_handle_t *)handle, NULL);
    uv_stop(handle->loop);
}

static void remove_db_files(const char *path) {
    unlink(path);
    char sidecar[256];
    snprintf(sidecar, sizeof(sidecar), "%s-wal", path);
    unlink(sidecar);
    snprintf(sidecar, sizeof(sidecar), "%s-shm", path);
    unlink(sidecar);
}

static void insert_rows(sqlite_svc_t *svc, int normal_count) {
    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    assert(db != NULL);
    assert(sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_stmt *stmt = NULL;
    assert(sqlite3_prepare_v2(db,
                              "INSERT INTO telemetry(wall_ts_us, tag_id, ts, val, q, synced) "
                              "VALUES (?, ?, ?, ?, 0, 0);",
                              -1, &stmt, NULL) == SQLITE_OK);
    /* 毒丸在队头（最小 wall_ts_us） */
    sqlite3_bind_int64(stmt, 1, 1700000000000000LL);
    sqlite3_bind_int(stmt, 2, (int)POISON_TAG);
    sqlite3_bind_int64(stmt, 3, 0);
    sqlite3_bind_double(stmt, 4, NAN); /* NaN 毒丸（勿用 0.0/0.0，UBSan 报除零） */
    assert(sqlite3_step(stmt) == SQLITE_DONE);
    sqlite3_reset(stmt);
    for (int i = 0; i < normal_count; i++) {
        sqlite3_bind_int64(stmt, 1, 1700000000000000LL + 1 + i);
        sqlite3_bind_int(stmt, 2, (int)NORMAL_TAG);
        sqlite3_bind_int64(stmt, 3, i);
        sqlite3_bind_double(stmt, 4, 220.0 + i * 0.01);
        assert(sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_reset(stmt);
    }
    sqlite3_finalize(stmt);
    assert(sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK);
}

typedef struct {
    uv_loop_t loop;
    sqlite_svc_t *svc;
    snf_store_port_t store;
    snf_manager_storage_t storage;
    snf_manager_t *mgr;
} fixture_t;

static void fixture_open(fixture_t *f, const char *path, int normal_count, int poison_rc) {
    remove_db_files(path);
    uv_loop_init(&f->loop);
    sqlite_config_t cfg = {
        .strategy = STRATEGY_LITE, .db_path = path, .batch_size = 0, .flush_interval_ms = 0};
    f->svc = sqlite_svc_create(&f->loop, &cfg);
    assert(f->svc != NULL);
    assert(sqlite_service_schema_version() >= 24);
    insert_rows(f->svc, normal_count);

    g_delivered = 0;
    g_poison_attempts = 0;
    g_poison_rc = poison_rc;
    g_target_delivered = normal_count;

    f->store = snf_sqlite_store_port(f->svc);
    snf_config_t snf_cfg = {.store = &f->store,
                            .loop = &f->loop,
                            .publish_fn = mock_publish,
                            .sync_batch_size = SNF_MAX_BATCH,
                            .sync_interval_ms = 10};
    f->mgr = snf_manager_create_in(&f->storage, &snf_cfg);
    assert(f->mgr != NULL);
    snf_manager_set_online(f->mgr, true);

    uv_timer_init(&f->loop, &g_watchdog);
    uv_timer_start(&g_watchdog, on_watchdog, 10, 10);
    /* 看门狗上限：10 秒内未送达完则 uv_run 返回后断言失败 */
    uv_timer_init(&f->loop, &g_deadline);
    uv_timer_start(&g_deadline, on_deadline, 10000, 0);
    uv_run(&f->loop, UV_RUN_DEFAULT);
    if (!uv_is_closing((uv_handle_t *)&g_deadline)) uv_close((uv_handle_t *)&g_deadline, NULL);
    uv_run(&f->loop, UV_RUN_NOWAIT);
}

static void fixture_close(fixture_t *f, const char *path) {
    snf_manager_destroy(f->mgr);
    uv_run(&f->loop, UV_RUN_NOWAIT);
    sqlite_svc_destroy(f->svc);
    uv_loop_close(&f->loop);
    remove_db_files(path);
}

static void test_poison_isolation(void) {
    fixture_t f;
    fixture_open(&f, "/tmp/test_snf_quarantine.db", 1000, -1);

    printf("delivered=%d poison_attempts=%d\n", g_delivered, g_poison_attempts);
    assert(g_delivered == 1000);       /* 正常 100% 送达 */
    assert(g_poison_attempts == SNF_MAX_POISON_RETRIES);

    snf_quarantine_record_t list[4];
    uint32_t count = 0;
    assert(f.store.quarantine_list(f.store.ctx, list, 4, &count) == 0);
    assert(count == 1);
    assert(list[0].record.tag_id == POISON_TAG);
    assert(list[0].fail_count == SNF_MAX_POISON_RETRIES);
    assert(list[0].quarantined_at_ms > 0);

    int unsynced = -1;
    assert(f.store.count_unsynced(f.store.ctx, &unsynced) == 0 && unsynced == 0);

    /* purge 不存在的返回 1 */
    assert(f.store.quarantine_purge(f.store.ctx, 123, POISON_TAG) == 1);

    /* _archive_backfill 限速通道移回补发 */
    uint32_t moved = 0;
    assert(snf_manager_archive_backfill(f.mgr, 10, &moved) == 0);
    assert(moved == 1);
    assert(f.store.quarantine_list(f.store.ctx, list, 4, &count) == 0 && count == 0);
    assert(f.store.count_unsynced(f.store.ctx, &unsynced) == 0 && unsynced == 1);

    /* 直接端口往返：move -> purge */
    snf_record_t rec = {.wall_ts_us = 1700000000000000ULL, .tag_id = POISON_TAG};
    assert(f.store.quarantine_move(f.store.ctx, &rec, 3, -1, "test") == 0);
    assert(f.store.quarantine_purge(f.store.ctx, rec.wall_ts_us, POISON_TAG) == 0);
    assert(f.store.quarantine_retry(f.store.ctx, rec.wall_ts_us, POISON_TAG) == 1);

    fixture_close(&f, "/tmp/test_snf_quarantine.db");
    printf("poison isolation ok\n");
}

static void test_permanent_immediate(void) {
    fixture_t f;
    fixture_open(&f, "/tmp/test_snf_quarantine_perm.db", 10, SNF_PUBLISH_ERR_PERMANENT);
    assert(g_delivered == 10);
    assert(g_poison_attempts == 1); /* 永久错误不等 3 次 */
    snf_quarantine_record_t list[4];
    uint32_t count = 0;
    assert(f.store.quarantine_list(f.store.ctx, list, 4, &count) == 0 && count == 1);
    assert(list[0].err_code == SNF_PUBLISH_ERR_PERMANENT);
    fixture_close(&f, "/tmp/test_snf_quarantine_perm.db");
    printf("permanent immediate ok\n");
}

static void test_token_bucket(void) {
    snf_token_bucket_t bucket;
    snf_token_bucket_init(&bucket, 10, 1000);
    assert(snf_token_bucket_take(&bucket, 10, 1000) == 10); /* 突发上限 */
    assert(snf_token_bucket_take(&bucket, 10, 1000) == 0);  /* 桶空 */
    assert(snf_token_bucket_take(&bucket, 10, 1500) == 5);  /* 500ms 补 5 */
    assert(snf_token_bucket_take(&bucket, 3, 1500) == 0);
    assert(snf_token_bucket_take(&bucket, 100, 11500) == 10); /* 封顶不累积 */
    printf("token bucket ok\n");
}

/* Partial backfill failure must still report how many records moved:
 * retry failing mid-batch (rc 0 with moved > 0) and list failing after
 * a full batch moved (rc -1) both write *out_moved. */
typedef struct {
    int list_calls;
    int retry_calls;
    int retry_fail_at; /* 1-based retry call to fail; 0 = never */
    int list_fail_at;  /* 1-based list call to fail; 0 = never */
} fake_backfill_t;

static int fake_quarantine_list(void *ctx, snf_quarantine_record_t *out, uint32_t cap,
                                uint32_t *out_count) {
    fake_backfill_t *fake = (fake_backfill_t *)ctx;
    fake->list_calls++;
    if (fake->list_fail_at == fake->list_calls) return -1;
    for (uint32_t i = 0; i < cap; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        out[i].record.wall_ts_us = 1000 + i;
        out[i].record.tag_id = 7;
    }
    *out_count = cap;
    return 0;
}

static int fake_quarantine_retry(void *ctx, uint64_t wall_ts_us, uint32_t tag_id) {
    fake_backfill_t *fake = (fake_backfill_t *)ctx;
    (void)wall_ts_us;
    (void)tag_id;
    fake->retry_calls++;
    return fake->retry_fail_at == fake->retry_calls ? -1 : 0;
}

static int fake_publish_ok(void *ud, const PipeMsg *msg, uint64_t wall_ts_us) {
    (void)ud;
    (void)msg;
    (void)wall_ts_us;
    return 0;
}

static void test_backfill_partial_failure_reports_moved(void) {
    uv_loop_t loop;
    assert(uv_loop_init(&loop) == 0);

    /* Retry fails on the 3rd record: rc 0, moved == 2 (not 0). */
    fake_backfill_t fake = {.retry_fail_at = 3};
    snf_store_port_t store = {.ctx = &fake,
                              .quarantine_list = fake_quarantine_list,
                              .quarantine_retry = fake_quarantine_retry};
    snf_config_t cfg = {.store = &store,
                        .loop = &loop,
                        .publish_fn = fake_publish_ok,
                        .archive_backfill_per_sec = 1000};
    snf_manager_storage_t storage;
    snf_manager_t *mgr = snf_manager_create_in(&storage, &cfg);
    assert(mgr != NULL);
    uint32_t moved = 999;
    assert(snf_manager_archive_backfill(mgr, 10, &moved) == 0);
    assert(moved == 2);
    snf_manager_destroy(mgr);
    uv_run(&loop, UV_RUN_NOWAIT);

    /* List fails after a full batch (64) moved: rc -1, moved == 64. */
    fake_backfill_t fake2 = {.list_fail_at = 2};
    store.ctx = &fake2;
    snf_manager_storage_t storage2;
    mgr = snf_manager_create_in(&storage2, &cfg);
    assert(mgr != NULL);
    moved = 999;
    assert(snf_manager_archive_backfill(mgr, 100, &moved) == -1);
    assert(moved == SNF_MAX_BATCH);
    snf_manager_destroy(mgr);
    uv_run(&loop, UV_RUN_NOWAIT);
    uv_loop_close(&loop);
    printf("backfill partial failure moved ok\n");
}

int main(void) {
    printf("=== Test SnF Poison Quarantine (ADR-0025) ===\n");
    test_token_bucket();
    test_backfill_partial_failure_reports_moved();
    test_poison_isolation();
    test_permanent_immediate();
    printf("=== Passed ===\n");
    return 0;
}
