/**
 * @file test_dcu_698_report.c
 * @brief 698 主动上报队列：内存与持久化（SQLite）两条路径，CHOICE[1]/[2]（ADR-0017）。
 */
#include <cmocka.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "dcu_698_report.h"
#include "dcu_698_var.h"
#include "dlt698_codec.h"
/* 事件对象（Class 24，OI 3000/3005）的属性 4：当前记录数。 */
#define EVENT_COUNT_OAD(oi) (((uint32_t)(oi) << 16) | (4u << 8))

static char g_path[256];
static sqlite3 *g_db;

static void open_db(void) {
    snprintf(g_path, sizeof(g_path), "/tmp/dcu_698_report_test_%d.db", (int)getpid());
    unlink(g_path);
    char side[300];
    snprintf(side, sizeof(side), "%s-wal", g_path);
    unlink(side);
    snprintf(side, sizeof(side), "%s-shm", g_path);
    unlink(side);
    assert_int_equal(sqlite3_open(g_path, &g_db), SQLITE_OK);
    assert_int_equal(dcu_698_report_bind(g_db), 0);
}

static void close_db(void) {
    dcu_698_report_unbind();
    if (g_db) sqlite3_close(g_db);
    g_db = NULL;
    unlink(g_path);
    char side[300];
    snprintf(side, sizeof(side), "%s-wal", g_path);
    unlink(side);
    snprintf(side, sizeof(side), "%s-shm", g_path);
    unlink(side);
}

static int queue_rows(void) {
    sqlite3_stmt *stmt = NULL;
    int n = -1;
    if (sqlite3_prepare_v2(g_db, "SELECT count(*) FROM dcu_698_report_queue;", -1, &stmt, NULL) ==
            SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        n = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return n;
}

static void test_event_produces_exactly_one_report(void **state) {
    (void)state;
    dcu_698_report_reset();
    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3000), DCU_698_TAG_LONG_UNSIGNED, 3);
    uint8_t body[64];
    size_t len = 0;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    /* CHOICE[1] | PIID | 个数 | OAD | Get-Result[1] | long-unsigned 3 */
    static const uint8_t want_tail[] = {0x30, 0x00, 0x04, 0x00, 0x01, 0x12, 0x00, 0x03};
    assert_true(len == 3 + sizeof(want_tail));
    assert_int_equal(body[0], DLT698_REPORT_LIST);
    assert_int_equal(body[2], 0x01);
    assert_memory_equal(body + 3, want_tail, sizeof(want_tail));
    len = 1;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(len, 0);
}

static void test_two_events_batch_into_one_report(void **state) {
    (void)state;
    dcu_698_report_reset();
    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3000), DCU_698_TAG_LONG_UNSIGNED, 1);
    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3005), DCU_698_TAG_LONG_UNSIGNED, 2);
    uint8_t body[64];
    size_t len = 0;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(body[0], DLT698_REPORT_LIST);
    assert_int_equal(body[2], 0x02);
}

/* D-41 / ADR-0017 的核心判据：断链期间入队的条目跨进程重启仍可取出。 */
static void test_persistent_queue_survives_restart(void **state) {
    (void)state;
    open_db();
    dcu_698_report_reset();
    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3000), DCU_698_TAG_LONG_UNSIGNED, 3);
    assert_int_equal(queue_rows(), 1);
    /* 重启：解绑并关闭数据库，再打开同一个文件。 */
    dcu_698_report_unbind();
    sqlite3_close(g_db);
    g_db = NULL;
    assert_int_equal(sqlite3_open(g_path, &g_db), SQLITE_OK);
    assert_int_equal(dcu_698_report_bind(g_db), 0);
    uint8_t body[64];
    size_t len = 0;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_true(len > 0);
    assert_int_equal(body[0], DLT698_REPORT_LIST);
    assert_int_equal(body[2], 0x01);
    len = 1;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(len, 0);
    close_db();
}

static void test_record_choices_encode_and_persist(void **state) {
    (void)state;
    open_db();
    dcu_698_report_reset();
    /* A-ResultRecord：RCSD(1 × CSD[0] OAD 0x20000200) | CHOICE[1] | 1 行 | Data。 */
    static const uint8_t record[] = {0x01, 0x00, 0x20, 0x00, 0x02, 0x00,
                                     0x01, 0x01, 0x12, 0x00, 0xDC};
    assert_int_equal(dcu_698_report_enqueue_record(0x30000600u, record, sizeof(record)), 0);
    assert_int_equal(queue_rows(), 1);
    dcu_698_report_unbind();
    sqlite3_close(g_db);
    g_db = NULL;
    assert_int_equal(sqlite3_open(g_path, &g_db), SQLITE_OK);
    assert_int_equal(dcu_698_report_bind(g_db), 0);
    uint8_t body[128];
    size_t len = 0;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(body[0], DLT698_REPORT_RECORD_LIST);
    assert_int_equal(body[2], 0x01);
    static const uint8_t oad[4] = {0x30, 0x00, 0x06, 0x00};
    assert_memory_equal(body + 3, oad, sizeof(oad));
    assert_memory_equal(body + 7, record, sizeof(record));
    assert_int_equal(len, 7 + sizeof(record));
    close_db();
}

static void test_raw_data_choice_is_supported(void **state) {
    (void)state;
    open_db();
    dcu_698_report_reset();
    static const uint8_t data[] = {0x01, 0x00}; /* 空 array */
    assert_int_equal(dcu_698_report_enqueue_data(0x30110200u, data, sizeof(data)), 0);
    uint8_t body[64];
    size_t len = 0;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(body[0], DLT698_REPORT_LIST);
    assert_int_equal(body[2], 0x01);
    static const uint8_t tail[] = {0x30, 0x11, 0x02, 0x00, 0x01, 0x01, 0x00};
    assert_memory_equal(body + 3, tail, sizeof(tail));
    close_db();
}

static void test_queue_is_bounded(void **state) {
    (void)state;
    open_db();
    dcu_698_report_reset();
    for (int i = 0; i < 300; i++) {
        dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3000), DCU_698_TAG_LONG_UNSIGNED, i);
    }
    assert_int_equal(queue_rows(), 256);
    close_db();
}

static void test_db_poison_scalar_is_dropped_and_queue_advances(void **state) {
    (void)state;
    open_db();
    dcu_698_report_reset();
    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3000), 0x00, 0); /* width 0: unencodable */
    assert_int_equal(queue_rows(), 1);
    uint8_t body[64];
    size_t len = 1;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(len, 0);
    assert_int_equal(queue_rows(), 0); /* poison head must be dropped, not block */

    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3000), 0x00, 0);
    dcu_698_report_enqueue(EVENT_COUNT_OAD(0x3005), DCU_698_TAG_LONG_UNSIGNED, 9);
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_true(len > 0);
    assert_int_equal(body[0], DLT698_REPORT_LIST);
    assert_int_equal(queue_rows(), 0);
    close_db();
}

static void test_db_batch_falls_back_to_single_and_drops_oversized(void **state) {
    (void)state;
    open_db();
    dcu_698_report_reset();
    static const uint8_t small[] = {0x01, 0x01, 0x12, 0x00, 0x01};
    uint8_t large[300];
    memset(large, 0x12, sizeof(large));
    assert_int_equal(dcu_698_report_enqueue_record(0x30000600u, small, sizeof(small)), 0);
    assert_int_equal(dcu_698_report_enqueue_record(0x30000600u, large, sizeof(large)), 0);
    assert_int_equal(queue_rows(), 2);

    uint8_t body[64];
    size_t len = 0;
    /* Batch of two does not fit in 64 bytes; fall back to encoding the head alone. */
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_true(len > 0);
    assert_int_equal(queue_rows(), 1);

    /* The oversized head cannot fit even alone: log, drop, and advance. */
    len = 1;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(len, 0);
    assert_int_equal(queue_rows(), 0);
    close_db();
}

static void test_memory_batch_falls_back_and_drops_oversized(void **state) {
    (void)state;
    dcu_698_report_unbind();
    dcu_698_report_reset();
    static const uint8_t small[] = {0x01, 0x01, 0x12, 0x00, 0x01};
    uint8_t large[300];
    memset(large, 0x12, sizeof(large));
    assert_int_equal(dcu_698_report_enqueue_record(0x30000600u, small, sizeof(small)), 0);
    assert_int_equal(dcu_698_report_enqueue_record(0x30000600u, large, sizeof(large)), 0);

    uint8_t body[64];
    size_t len = 0;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_true(len > 0);
    len = 1;
    assert_int_equal(dcu_698_report_next(NULL, body, sizeof(body), &len), 0);
    assert_int_equal(len, 0);
    dcu_698_report_reset();
}

/* 表96 的记录型外壳：新编码入口可用，旧 choice 参数入口保持显式拒绝。 */
static void test_record_list_report_is_explicitly_unsupported(void **state) {
    (void)state;
    uint8_t body[64];
    size_t len = 0;
    assert_int_equal(dlt698_encode_report_notification(body, sizeof(body),
                                                       DLT698_REPORT_RECORD_LIST, 1, NULL, 0,
                                                       &len),
                     DLT698_REPORT_UNSUPPORTED_RECORD);
    static const uint8_t record[] = {0x00, 0x01, 0x01, 0x12, 0x01};
    dlt698_report_record_t item = {.oad = 0x30000600u, .record = record, .record_len = sizeof(record)};
    assert_int_equal(dlt698_encode_report_record_notification(body, sizeof(body), 1, &item, 1,
                                                              &len),
                     0);
    assert_int_equal(body[0], DLT698_REPORT_RECORD_LIST);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_event_produces_exactly_one_report),
        cmocka_unit_test(test_two_events_batch_into_one_report),
        cmocka_unit_test(test_persistent_queue_survives_restart),
        cmocka_unit_test(test_record_choices_encode_and_persist),
        cmocka_unit_test(test_raw_data_choice_is_supported),
        cmocka_unit_test(test_queue_is_bounded),
        cmocka_unit_test(test_record_list_report_is_explicitly_unsupported),
        cmocka_unit_test(test_db_poison_scalar_is_dropped_and_queue_advances),
        cmocka_unit_test(test_db_batch_falls_back_to_single_and_drops_oversized),
        cmocka_unit_test(test_memory_batch_falls_back_and_drops_oversized),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
