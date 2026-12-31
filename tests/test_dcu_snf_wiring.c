/**
 * @file test_dcu_snf_wiring.c
 * @brief D-41：DCU 北向 SnF 装配到 infra/storage SQLite adapter，并跨重启保留。
 */
#include <cmocka.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>
#include "dcu_north_adapter.h"
#include "pipe_msg.h"
#include "snf_manager.h"
#include "sqlite_service.h"

#define SNF_TAG 0x20000200u

static char g_path[256];

static void remove_db(const char *path) {
    unlink(path);
    char side[320];
    snprintf(side, sizeof(side), "%s-wal", path);
    unlink(side);
    snprintf(side, sizeof(side), "%s-shm", path);
    unlink(side);
}

static void make_path(char *out, size_t cap) {
    snprintf(out, cap, "/tmp/dcu_snf_test_%d.db", (int)getpid());
    remove_db(out);
}

static void test_store_survives_process_restart(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    make_path(g_path, sizeof(g_path));
    dcu_north_snf_store_t first;
    assert_int_equal(dcu_north_snf_open(&loop, g_path, &first), 0);
    assert_non_null(first.driver);
    assert_non_null(first.driver->ops);
    assert_non_null(first.driver->ops->insert_at);
    int unsynced = -1;
    assert_int_equal(first.port.count_unsynced(first.port.ctx, &unsynced), 0);
    assert_int_equal(unsynced, 0);
    PipeMsg msg;
    pipe_msg_init_scalar(&msg, SNF_TAG, 220.5, 1234);
    assert_int_equal(first.port.insert(first.port.ctx, &msg, 1000001ULL), 0);
    assert_int_equal(first.port.count_unsynced(first.port.ctx, &unsynced), 0);
    assert_int_equal(unsynced, 1);
    /* 模拟进程重启：关闭后重新打开同一个文件。 */
    dcu_north_snf_close(&first);
    dcu_north_snf_store_t second;
    assert_int_equal(dcu_north_snf_open(&loop, g_path, &second), 0);
    assert_int_equal(second.port.count_unsynced(second.port.ctx, &unsynced), 0);
    assert_int_equal(unsynced, 1);
    snf_record_t rec;
    uint32_t got = 0;
    assert_int_equal(second.port.read_unsynced(second.port.ctx, 4, &rec, 1, &got), 0);
    assert_int_equal(got, 1);
    assert_int_equal(rec.tag_id, SNF_TAG);
    assert_true(rec.value > 220.4 && rec.value < 220.6);
    assert_int_equal(second.port.mark_synced(second.port.ctx, &rec, 1), 0);
    assert_int_equal(second.port.count_unsynced(second.port.ctx, &unsynced), 0);
    assert_int_equal(unsynced, 0);
    dcu_north_snf_close(&second);
    remove_db(g_path);
    assert_int_equal(uv_loop_close(&loop), 0);
}

static void test_open_rejects_invalid_arguments(void **state) {
    (void)state;
    dcu_north_snf_store_t store;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    assert_int_equal(dcu_north_snf_open(NULL, "/tmp/x.db", &store), -1);
    assert_int_equal(dcu_north_snf_open(&loop, "", &store), -1);
    dcu_north_snf_close(NULL);
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_store_survives_process_restart),
        cmocka_unit_test(test_open_rejects_invalid_arguments),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
