/**
 * @file test_app_point_history.c
 * @brief App point history: append/query, dedup key, retention, quota, 1m rollup,
 *        reopen and a kill-before-COMMIT crash seam.
 */

#include <cmocka.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "app_point_history_sqlite.h"

static sqlite3_int64 scalar_i64(const char *path, const char *sql) {
    sqlite3 *db = NULL;
    assert_int_equal(sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL), SQLITE_OK);
    sqlite3_stmt *stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL), SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    sqlite3_int64 value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return value;
}

static sqlite3_int64 count_rows(const char *path, const char *table) {
    char sql[128];
    snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM %s;", table);
    return scalar_i64(path, sql);
}

static double scalar_double(const char *path, const char *sql) {
    sqlite3 *db = NULL;
    assert_int_equal(sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL), SQLITE_OK);
    sqlite3_stmt *stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL), SQLITE_OK);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    double value = sqlite3_column_double(stmt, 0);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return value;
}

static app_point_history_port_t *open_port(const char *path,
                                           const app_point_history_policy_t *policy) {
    app_point_history_port_t *port = NULL;
    char reason[128];
    assert_int_equal(app_point_history_sqlite_open(path, policy, &port, reason, sizeof(reason)), 0);
    assert_non_null(port);
    return port;
}

static void append(app_point_history_port_t *port, const char *app_id, const char *point,
                   const char *version, int64_t ts, uint64_t seq, double value,
                   uint8_t quality) {
    assert_int_equal(app_point_history_append(port, app_id, point, version, ts, seq, value,
                                              quality),
                     0);
}

static size_t query(app_point_history_port_t *port, const char *app_id, const char *version,
                    const char *point, uint64_t end_ts, size_t limit, edge_history_row_t *rows,
                    size_t cap, char *cursor, size_t cursor_cap) {
    edge_history_source_t source;
    app_point_history_source(port, &source);
    size_t count = 0;
    assert_int_equal(source.query(source.ctx, app_id, version, point, end_ts, limit, rows,
                                  &count, cursor, cursor_cap),
                     0);
    assert_true(count <= cap);
    return count;
}

static void test_append_query_and_reopen(void **state) {
    (void)state;
    const char *path = "test_app_point_history_write.db";
    unlink(path);
    app_point_history_port_t *port = open_port(path, NULL);
    append(port, "demo", "value", "3", 1000, 1, 1.5, 0);
    append(port, "demo", "value", "3", 1000, 2, 2.5, 0);
    append(port, "demo", "other", "3", 2000, 3, 3.5, 1);
    assert_int_equal(app_point_history_flush(port), 0);

    edge_history_row_t rows[8];
    char cursor[64] = "";
    size_t count = query(port, "demo", "3", NULL, 3000, 2, rows, 8, cursor, sizeof(cursor));
    assert_int_equal(count, 2);
    assert_true(cursor[0] != '\0');
    assert_string_equal(rows[0].point, "other");
    assert_int_equal(rows[0].source_ts, 2000);
    assert_int_equal(rows[0].seq, 3);
    assert_float_equal(rows[0].value, 3.5, 0.0);
    assert_int_equal(rows[0].quality, 1);
    assert_string_equal(rows[0].contract_version, "3");

    count = query(port, "demo", "3", NULL, 3000, 8, rows, 8, cursor, sizeof(cursor));
    assert_int_equal(count, 1);
    assert_string_equal(rows[0].point, "value");
    assert_int_equal(rows[0].source_ts, 1000);
    assert_int_equal(rows[0].seq, 1);
    assert_true(cursor[0] == '\0');

    count = query(port, "demo", "3", "value", 3000, 8, rows, 8, cursor, sizeof(cursor));
    assert_int_equal(count, 2);
    assert_int_equal(rows[0].seq, 2);
    assert_int_equal(rows[1].seq, 1);

    app_point_history_sqlite_close(port);

    /* Reopen proves the file, not the process, holds the history. */
    port = open_port(path, NULL);
    count = query(port, "demo", "3", NULL, 3000, 8, rows, 8, cursor, sizeof(cursor));
    assert_int_equal(count, 3);
    assert_string_equal(rows[0].point, "other");
    app_point_history_sqlite_close(port);
    unlink(path);
}

static void test_dedup_key(void **state) {
    (void)state;
    const char *path = "test_app_point_history_dedup.db";
    unlink(path);
    app_point_history_port_t *port = open_port(path, NULL);
    append(port, "demo", "value", "1", 500, 9, 1.0, 0);
    assert_int_equal(app_point_history_flush(port), 0);
    /* Same (app, point, contract, ts, seq) is one row even across commits. */
    append(port, "demo", "value", "1", 500, 9, 1.0, 0);
    assert_int_equal(app_point_history_flush(port), 0);
    assert_int_equal(count_rows(path, "app_point_history"), 1);
    app_point_history_sqlite_close(port);
    unlink(path);
}

static void test_downsample_keeps_last_good(void **state) {
    (void)state;
    const char *path = "test_app_point_history_downsample.db";
    unlink(path);
    app_point_history_port_t *port = open_port(path, NULL);
    /* Minute 0: last good is 2.0; the later bad sample must not replace it. */
    append(port, "demo", "value", "1", 1000, 1, 1.0, 0);
    append(port, "demo", "value", "1", 2000, 2, 2.0, 0);
    append(port, "demo", "value", "1", 3000, 3, 99.0, 2);
    /* Minute 1 has only a bad sample, so it produces no 1m row. */
    append(port, "demo", "value", "1", 61000, 4, 7.0, 2);
    assert_int_equal(app_point_history_flush(port), 0);
    assert_int_equal(app_point_history_downsample(port, 120000), 0);

    assert_int_equal(count_rows(path, "app_point_history_1m"), 1);
    assert_float_equal(scalar_double(path, "SELECT value FROM app_point_history_1m;"), 2.0, 0.0);
    assert_int_equal(scalar_i64(path, "SELECT bucket_ts FROM app_point_history_1m;"), 0);

    /* Idempotent: a second hourly pass does not add or change rows. */
    assert_int_equal(app_point_history_downsample(port, 240000), 0);
    assert_int_equal(count_rows(path, "app_point_history_1m"), 1);
    app_point_history_sqlite_close(port);
    unlink(path);
}

static void test_retention_raw_and_minute(void **state) {
    (void)state;
    const char *path = "test_app_point_history_retention.db";
    unlink(path);
    app_point_history_policy_t policy = {.raw_retention_ms = 1000,
                                         .minute_retention_ms = 60000,
                                         .per_app_bytes = 0,
                                         .global_bytes = 0};
    app_point_history_port_t *port = open_port(path, &policy);
    append(port, "demo", "value", "1", 10000, 1, 1.0, 0);
    append(port, "demo", "value", "1", 70000, 2, 2.0, 0);
    assert_int_equal(app_point_history_flush(port), 0);
    assert_int_equal(app_point_history_downsample(port, 120000), 0);
    assert_int_equal(count_rows(path, "app_point_history_1m"), 2);

    assert_int_equal(app_point_history_retain(port, 120000), 0);
    /* Raw is older than 1s; 1m bucket 0 is older than 60s, bucket 60000 survives. */
    assert_int_equal(count_rows(path, "app_point_history"), 0);
    assert_int_equal(count_rows(path, "app_point_history_1m"), 1);
    assert_true(app_point_history_pruned_rows(port) >= 3);
    app_point_history_sqlite_close(port);
    unlink(path);
}

static void test_quota_per_app_deletes_oldest_raw(void **state) {
    (void)state;
    const char *path = "test_app_point_history_quota_app.db";
    unlink(path);
    app_point_history_policy_t policy = {.raw_retention_ms = 0,
                                         .minute_retention_ms = 0,
                                         .per_app_bytes = 200,
                                         .global_bytes = 0};
    app_point_history_port_t *port = open_port(path, &policy);
    for (int i = 0; i < 20; i++) {
        append(port, "demo", "value", "1", 1000 + i, (uint64_t)(i + 1), (double)i, 0);
    }
    assert_int_equal(app_point_history_flush(port), 0);
    assert_int_equal(app_point_history_retain(port, 2000), 0);

    sqlite3_int64 remaining = count_rows(path, "app_point_history");
    assert_true(remaining > 0);
    assert_true(remaining <= 6);
    /* The newest row stays; trimming starts from the oldest raw row. */
    assert_int_equal(scalar_i64(path, "SELECT MAX(seq) FROM app_point_history;"), 20);
    assert_true(app_point_history_pruned_rows(port) > 0);
    app_point_history_sqlite_close(port);
    unlink(path);
}

static void test_quota_global_deletes_oldest_raw(void **state) {
    (void)state;
    const char *path = "test_app_point_history_quota_global.db";
    unlink(path);
    app_point_history_policy_t policy = {.raw_retention_ms = 0,
                                         .minute_retention_ms = 0,
                                         .per_app_bytes = 0,
                                         .global_bytes = 200};
    app_point_history_port_t *port = open_port(path, &policy);
    for (int i = 0; i < 10; i++) {
        append(port, "app_a", "value", "1", 1000 + i, (uint64_t)(i + 1), (double)i, 0);
        append(port, "app_b", "value", "1", 1000 + i, (uint64_t)(i + 11), (double)i, 0);
    }
    assert_int_equal(app_point_history_flush(port), 0);
    assert_int_equal(app_point_history_retain(port, 2000), 0);
    sqlite3_int64 remaining = count_rows(path, "app_point_history");
    assert_true(remaining > 0);
    assert_true(remaining <= 6);
    app_point_history_sqlite_close(port);
    unlink(path);
}

/* A full/read-only disk leaves rows queued; close must not spin or hang on the
 * writer thread. RLIMIT_FSIZE turns every growing write into EFBIG. */
static void test_close_is_prompt_when_database_unwritable(void **state) {
    (void)state;
    const char *path = "test_app_point_history_full.db";
    unlink(path);
    app_point_history_port_t *port = open_port(path, NULL);

    struct rlimit saved;
    assert_int_equal(getrlimit(RLIMIT_FSIZE, &saved), 0);
    struct rlimit zero = {.rlim_cur = 0, .rlim_max = saved.rlim_max};
    assert_int_not_equal(signal(SIGXFSZ, SIG_IGN), SIG_ERR);
    assert_int_equal(setrlimit(RLIMIT_FSIZE, &zero), 0);

    for (int i = 0; i < 4; i++) {
        append(port, "demo", "value", "1", 1000 + i, (uint64_t)(i + 1), (double)i, 0);
    }
    /* The write fails, so the rows stay queued for the writer thread to retry. */
    assert_int_equal(app_point_history_flush(port), -1);

    struct timespec start;
    struct timespec end;
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &start), 0);
    app_point_history_sqlite_close(port);
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &end), 0);
    long elapsed_ms =
        (end.tv_sec - start.tv_sec) * 1000L + (end.tv_nsec - start.tv_nsec) / 1000000L;
    assert_true(elapsed_ms < 5000);

    assert_int_equal(setrlimit(RLIMIT_FSIZE, &saved), 0);
    (void)signal(SIGXFSZ, SIG_DFL);
    unlink(path);
}

static void test_crash_before_commit_rolls_back(void **state) {
    (void)state;
    const char *path = "test_app_point_history_crash.db";
    unlink(path);
    app_point_history_port_t *port = open_port(path, NULL);
    append(port, "demo", "value", "1", 1000, 1, 1.0, 0);
    assert_int_equal(app_point_history_flush(port), 0);
    app_point_history_sqlite_close(port);

    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        app_point_history_port_t *child = NULL;
        char reason[128];
        if (app_point_history_sqlite_open(path, NULL, &child, reason, sizeof(reason)) != 0) {
            _exit(12);
        }
        app_point_history_set_crash_before_commit(child, 1);
        if (app_point_history_append(child, "demo", "value", "1", 2000, 2, 2.0, 0) != 0) {
            _exit(14);
        }
        if (app_point_history_flush(child) != 0) _exit(14);
        _exit(14); /* the seam must have killed us before COMMIT */
    }
    int status = 0;
    assert_int_equal(waitpid(pid, &status, 0), pid);
    assert_true(WIFEXITED(status));
    assert_int_equal(WEXITSTATUS(status), 13);

    port = open_port(path, NULL);
    assert_int_equal(count_rows(path, "app_point_history"), 1);
    edge_history_row_t rows[4];
    char cursor[64] = "";
    size_t count = query(port, "demo", "1", NULL, 3000, 4, rows, 4, cursor, sizeof(cursor));
    assert_int_equal(count, 1);
    assert_int_equal(rows[0].source_ts, 1000);
    app_point_history_sqlite_close(port);
    unlink(path);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_append_query_and_reopen),
        cmocka_unit_test(test_dedup_key),
        cmocka_unit_test(test_downsample_keeps_last_good),
        cmocka_unit_test(test_retention_raw_and_minute),
        cmocka_unit_test(test_quota_per_app_deletes_oldest_raw),
        cmocka_unit_test(test_quota_global_deletes_oldest_raw),
        cmocka_unit_test(test_close_is_prompt_when_database_unwritable),
        cmocka_unit_test(test_crash_before_commit_rolls_back),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
