/**
 * @file test_time_sync.c
 * @brief Time quality: priority, holdover, invalid.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "edge_time_sync.h"

static edge_time_sync_t *make_ts(uint32_t holdover_ms) {
    void *storage = malloc(edge_time_sync_storage_size());
    assert_non_null(storage);
    edge_time_sync_config_t cfg = {.holdover_ms = holdover_ms};
    edge_time_sync_t *ts = edge_time_sync_init_in(storage, edge_time_sync_storage_size(), &cfg);
    assert_non_null(ts);
    return ts;
}

static void test_priority_and_holdover(void **state) {
    (void)state;
    edge_time_sync_t *ts = make_ts(1000);
    assert_int_equal(edge_time_sync_quality(ts, 0), TIME_Q_INVALID);
    assert_int_equal(edge_time_sync_report(ts, EDGE_TIME_SRC_IEC104, true, 100), 0);
    assert_int_equal(edge_time_sync_quality(ts, 150), TIME_Q_SYNCED);
    assert_int_equal(edge_time_sync_source(ts), EDGE_TIME_SRC_IEC104);
    /* Lower priority does not demote a fresh higher source. */
    assert_int_equal(edge_time_sync_report(ts, EDGE_TIME_SRC_SNTP, true, 200), 0);
    assert_int_equal(edge_time_sync_source(ts), EDGE_TIME_SRC_SNTP);
    assert_int_equal(edge_time_sync_report(ts, EDGE_TIME_SRC_IEC104, true, 300), 0);
    assert_int_equal(edge_time_sync_source(ts), EDGE_TIME_SRC_SNTP);
    /* PTP overrides SNTP. */
    assert_int_equal(edge_time_sync_report(ts, EDGE_TIME_SRC_PTP, true, 400), 0);
    assert_int_equal(edge_time_sync_source(ts), EDGE_TIME_SRC_PTP);
    assert_int_equal(edge_time_sync_quality(ts, 1400), TIME_Q_SYNCED);
    assert_int_equal(edge_time_sync_quality(ts, 1401), TIME_Q_HOLDOVER);
    assert_int_equal(edge_time_sync_report(ts, EDGE_TIME_SRC_PTP, false, 1500), 0);
    assert_int_equal(edge_time_sync_quality(ts, 1500), TIME_Q_INVALID);
    free(ts);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_priority_and_holdover),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
