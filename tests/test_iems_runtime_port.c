/**
 * @file test_iems_runtime_port.c
 * @brief P5-03e-C1: consumer-defined EV/PCS producer port and deterministic fake.
 *
 * Expected values come from the ticket's five-column spec (w1-specs-2026-12-01
 * P5-03e-C1 and WBS section 7), never from a run of the implementation. Hand
 * calculations:
 *
 * - EV total: three piles 10.0 + 12.5 + 7.5 = 30.0 kW.
 * - Freshness: ts = now - max_age (9000 at now 10000, max_age 3000) means age
 *   3000 and is accepted because the rule is <= max_age; age 3001 and
 *   ts = now + 1 are STALE.
 * - Missing: valid=false with a leftover 0.0 total, ts=0, and producer rc=-1
 *   are all MISSING, so no 0 kW is accepted as a measurement.
 * - PCS: two rows online -> all_online true; one offline -> all false, any
 *   true; both offline -> false/false; one invalid, zero-ts or stale row
 *   fails the whole roster.
 *
 * The fake is caller-owned test state: it sums three EV piles, serves two PCS
 * rows, and has no clock, allocation or randomness, so equal fake state yields
 * equal snapshots on every read.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "iems_ev_input_port.h"

#define NOW_MS 10000u
#define MAX_AGE_MS 3000u
#define EPS 1e-9
#define SENTINEL 0xA5

#define FAKE_PILES 3u
#define FAKE_PCS 2u

typedef struct {
    double pile_kw[FAKE_PILES];
    size_t pile_count;
    iems_pcs_snapshot_t pcs[FAKE_PCS];
    size_t pcs_count;
    uint64_t ev_ts_ms;
    bool ev_valid;
    int ev_rc;
    int pcs_rc;
    bool report_count_over_cap;
    int ev_reads;
    int pcs_reads;
} fake_producer_t;

static int fake_read_ev_power(void *ctx, iems_ev_power_snapshot_t *out) {
    fake_producer_t *f = (fake_producer_t *)ctx;
    f->ev_reads++;
    if (f->ev_rc != 0) return f->ev_rc;
    double total = 0.0;
    for (size_t i = 0; i < f->pile_count; ++i) total += f->pile_kw[i];
    *out = (iems_ev_power_snapshot_t){.p_ev_kw = total, .ts_ms = f->ev_ts_ms, .valid = f->ev_valid};
    return 0;
}

static int fake_read_pcs(void *ctx, iems_pcs_snapshot_t *out, size_t cap, size_t *out_count) {
    fake_producer_t *f = (fake_producer_t *)ctx;
    f->pcs_reads++;
    if (f->pcs_rc != 0) return f->pcs_rc;
    if (f->pcs_count > cap) return -2;
    for (size_t i = 0; i < f->pcs_count; ++i) out[i] = f->pcs[i];
    *out_count = f->report_count_over_cap ? cap + 1u : f->pcs_count;
    return 0;
}

static fake_producer_t fake_default(void) {
    fake_producer_t f;
    memset(&f, 0, sizeof f);
    f.pile_count = FAKE_PILES;
    f.pile_kw[0] = 10.0;
    f.pile_kw[1] = 12.5;
    f.pile_kw[2] = 7.5;
    f.ev_ts_ms = NOW_MS - 1000u;
    f.ev_valid = true;
    f.pcs_count = FAKE_PCS;
    f.pcs[0] = (iems_pcs_snapshot_t){
        .pcs_id = (uint8_t)1u, .p_kw = 25.0, .online = true, .ts_ms = NOW_MS - 500u, .valid = true};
    f.pcs[1] = (iems_pcs_snapshot_t){.pcs_id = (uint8_t)2u,
                                     .p_kw = -5.0,
                                     .online = true,
                                     .ts_ms = NOW_MS - 1500u,
                                     .valid = true};
    return f;
}

static iems_ev_input_port_t port_for(fake_producer_t *f) {
    return (iems_ev_input_port_t){
        .ctx = f, .read_ev_power = fake_read_ev_power, .read_pcs = fake_read_pcs};
}

static void assert_close(double actual, double expected) {
    assert_true(isfinite(actual));
    assert_true(fabs(actual - expected) <= EPS * fmax(1.0, fabs(expected)));
}

static void assert_ev_sentinel(const iems_ev_power_snapshot_t *snap) {
    iems_ev_power_snapshot_t expected;
    memset(&expected, SENTINEL, sizeof expected);
    assert_true(memcmp(snap, &expected, sizeof expected) == 0);
}

static void assert_pcs_reading_sentinel(const iems_pcs_reading_t *reading) {
    iems_pcs_reading_t expected;
    memset(&expected, SENTINEL, sizeof expected);
    assert_true(memcmp(reading, &expected, sizeof expected) == 0);
}

static void expect_ev_status(fake_producer_t *f, iems_ev_input_status_t expected) {
    iems_ev_input_port_t port = port_for(f);
    iems_ev_power_snapshot_t out;
    memset(&out, SENTINEL, sizeof out);
    const iems_ev_input_status_t status =
        iems_ev_input_read_ev_power(&port, NOW_MS, MAX_AGE_MS, &out);
    assert_int_equal(status, expected);
    if (expected != IEMS_EV_INPUT_OK) assert_ev_sentinel(&out);
}

static void expect_pcs_status(fake_producer_t *f, iems_ev_input_status_t expected) {
    iems_ev_input_port_t port = port_for(f);
    iems_pcs_reading_t out;
    memset(&out, SENTINEL, sizeof out);
    const iems_ev_input_status_t status = iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, &out);
    assert_int_equal(status, expected);
    if (expected != IEMS_EV_INPUT_OK) assert_pcs_reading_sentinel(&out);
}

static void test_ev_power_total_and_fresh_boundary(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    f.ev_ts_ms = NOW_MS - MAX_AGE_MS; /* age == max_age is fresh */
    iems_ev_input_port_t port = port_for(&f);
    iems_ev_power_snapshot_t out;
    memset(&out, SENTINEL, sizeof out);

    assert_int_equal(iems_ev_input_read_ev_power(&port, NOW_MS, MAX_AGE_MS, &out),
                     IEMS_EV_INPUT_OK);
    assert_close(out.p_ev_kw, 30.0); /* 10 + 12.5 + 7.5 */
    assert_int_equal(out.ts_ms, NOW_MS - MAX_AGE_MS);
    assert_true(out.valid);
    assert_int_equal(f.ev_reads, 1);
}

static void test_ev_power_stale_and_future(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    f.ev_ts_ms = NOW_MS - MAX_AGE_MS - 1u; /* age 3001 */
    expect_ev_status(&f, IEMS_EV_INPUT_STALE);
    f.ev_ts_ms = NOW_MS + 1u; /* future */
    expect_ev_status(&f, IEMS_EV_INPUT_STALE);
}

static void test_ev_power_missing_is_not_zero(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    /* A producer that leaves a 0.0 total must not turn into a 0 kW reading. */
    f.pile_kw[0] = 0.0;
    f.pile_kw[1] = 0.0;
    f.pile_kw[2] = 0.0;
    f.ev_valid = false;
    expect_ev_status(&f, IEMS_EV_INPUT_MISSING);

    f = fake_default();
    f.ev_ts_ms = 0u;
    expect_ev_status(&f, IEMS_EV_INPUT_MISSING);

    f = fake_default();
    f.ev_rc = -1;
    expect_ev_status(&f, IEMS_EV_INPUT_MISSING);
}

static void test_ev_power_bad_input(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    iems_ev_input_port_t port = port_for(&f);
    iems_ev_input_port_t no_read = port;
    no_read.read_ev_power = NULL;
    iems_ev_power_snapshot_t out;

    assert_int_equal(iems_ev_input_read_ev_power(NULL, NOW_MS, MAX_AGE_MS, &out),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_ev_power(&no_read, NOW_MS, MAX_AGE_MS, &out),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_ev_power(&port, NOW_MS, MAX_AGE_MS, NULL),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_ev_power(&port, 0u, MAX_AGE_MS, &out),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_ev_power(&port, NOW_MS, 0u, &out), IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(f.ev_reads, 0); /* no bad call reached the producer */
}

static void test_pcs_all_online(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    iems_ev_input_port_t port = port_for(&f);
    iems_pcs_reading_t out;
    memset(&out, SENTINEL, sizeof out);

    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, &out), IEMS_EV_INPUT_OK);
    assert_int_equal(out.count, 2u);
    assert_true(out.all_online);
    assert_true(out.any_pcs_online);

    assert_int_equal(out.pcs[0].pcs_id, 1u);
    assert_close(out.pcs[0].p_kw, 25.0);
    assert_true(out.pcs[0].online);
    assert_int_equal(out.pcs[0].ts_ms, NOW_MS - 500u);
    assert_true(out.pcs[0].valid);

    assert_int_equal(out.pcs[1].pcs_id, 2u);
    assert_close(out.pcs[1].p_kw, -5.0);
    assert_true(out.pcs[1].online);
    assert_int_equal(out.pcs[1].ts_ms, NOW_MS - 1500u);
    assert_true(out.pcs[1].valid);
    assert_int_equal(f.pcs_reads, 1);
}

static void test_pcs_offline_is_data_not_missing(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    f.pcs[1].online = false;
    iems_ev_input_port_t port = port_for(&f);
    iems_pcs_reading_t out;
    memset(&out, SENTINEL, sizeof out);

    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, &out), IEMS_EV_INPUT_OK);
    assert_int_equal(out.count, 2u);
    assert_false(out.all_online);
    assert_true(out.any_pcs_online);
    assert_true(out.pcs[0].online);
    assert_false(out.pcs[1].online);

    f = fake_default();
    f.pcs[0].online = false;
    f.pcs[1].online = false;
    port = port_for(&f);
    memset(&out, SENTINEL, sizeof out);
    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, &out), IEMS_EV_INPUT_OK);
    assert_false(out.all_online);
    assert_false(out.any_pcs_online);
}

static void test_pcs_missing_and_stale_rows(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    f.pcs[0].valid = false;
    expect_pcs_status(&f, IEMS_EV_INPUT_MISSING);

    f = fake_default();
    f.pcs[1].ts_ms = 0u;
    expect_pcs_status(&f, IEMS_EV_INPUT_MISSING);

    f = fake_default();
    f.pcs[1].ts_ms = NOW_MS - MAX_AGE_MS - 1u;
    expect_pcs_status(&f, IEMS_EV_INPUT_STALE);

    f = fake_default();
    f.pcs_rc = -1;
    expect_pcs_status(&f, IEMS_EV_INPUT_MISSING);

    f = fake_default();
    f.pcs_count = 0u;
    expect_pcs_status(&f, IEMS_EV_INPUT_MISSING);
}

static void test_pcs_bad_input(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    iems_ev_input_port_t port = port_for(&f);
    iems_ev_input_port_t no_read = port;
    no_read.read_pcs = NULL;
    iems_pcs_reading_t out;

    assert_int_equal(iems_ev_input_read_pcs(NULL, NOW_MS, MAX_AGE_MS, &out),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_pcs(&no_read, NOW_MS, MAX_AGE_MS, &out),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, NULL),
                     IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_pcs(&port, 0u, MAX_AGE_MS, &out), IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, 0u, &out), IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(f.pcs_reads, 0);
}

static void test_pcs_cap_boundary(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    iems_pcs_snapshot_t rows[3];
    iems_pcs_snapshot_t sentinel[3];
    memset(rows, SENTINEL, sizeof rows);
    memset(sentinel, SENTINEL, sizeof sentinel);
    size_t count = 99u;

    assert_int_equal(fake_read_pcs(&f, rows, 2u, &count), 0);
    assert_int_equal(count, 2u);
    assert_int_equal(rows[0].pcs_id, 1u);
    assert_true(memcmp(&rows[2], &sentinel[2], sizeof rows[2]) == 0); /* no row 3 write */

    memset(rows, SENTINEL, sizeof rows);
    count = 99u;
    assert_int_equal(fake_read_pcs(&f, rows, 1u, &count), -2); /* roster does not fit */
    assert_int_equal(count, 99u);
    assert_true(memcmp(rows, sentinel, sizeof rows) == 0);
}

static void test_pcs_count_over_cap_rejected(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    f.report_count_over_cap = true;
    expect_pcs_status(&f, IEMS_EV_INPUT_BAD_INPUT);
    assert_int_equal(f.pcs_reads, 1);
}

static void test_fake_deterministic_and_copied(void **state) {
    (void)state;
    fake_producer_t f = fake_default();
    iems_ev_input_port_t port = port_for(&f);
    iems_ev_power_snapshot_t ev_a, ev_b;
    iems_pcs_reading_t pcs_a, pcs_b;

    assert_int_equal(iems_ev_input_read_ev_power(&port, NOW_MS, MAX_AGE_MS, &ev_a),
                     IEMS_EV_INPUT_OK);
    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, &pcs_a), IEMS_EV_INPUT_OK);
    assert_int_equal(iems_ev_input_read_ev_power(&port, NOW_MS, MAX_AGE_MS, &ev_b),
                     IEMS_EV_INPUT_OK);
    assert_int_equal(iems_ev_input_read_pcs(&port, NOW_MS, MAX_AGE_MS, &pcs_b), IEMS_EV_INPUT_OK);

    assert_close(ev_a.p_ev_kw, ev_b.p_ev_kw);
    assert_int_equal(ev_a.ts_ms, ev_b.ts_ms);
    assert_int_equal(ev_a.valid, ev_b.valid);
    assert_int_equal(pcs_a.count, pcs_b.count);
    assert_int_equal(pcs_a.all_online, pcs_b.all_online);
    assert_int_equal(pcs_a.any_pcs_online, pcs_b.any_pcs_online);
    for (size_t i = 0; i < pcs_a.count; ++i) {
        assert_int_equal(pcs_a.pcs[i].pcs_id, pcs_b.pcs[i].pcs_id);
        assert_close(pcs_a.pcs[i].p_kw, pcs_b.pcs[i].p_kw);
        assert_int_equal(pcs_a.pcs[i].online, pcs_b.pcs[i].online);
        assert_int_equal(pcs_a.pcs[i].ts_ms, pcs_b.pcs[i].ts_ms);
        assert_int_equal(pcs_a.pcs[i].valid, pcs_b.pcs[i].valid);
    }
    assert_int_equal(f.ev_reads, 2);
    assert_int_equal(f.pcs_reads, 2);

    /* The reading is a copy: later producer state cannot change it. */
    f.pile_kw[0] = 1000.0;
    f.ev_ts_ms = 1u;
    f.pcs[0].p_kw = 999.0;
    assert_close(ev_a.p_ev_kw, 30.0);
    assert_int_equal(ev_a.ts_ms, NOW_MS - 1000u);
    assert_close(pcs_a.pcs[0].p_kw, 25.0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_ev_power_total_and_fresh_boundary),
        cmocka_unit_test(test_ev_power_stale_and_future),
        cmocka_unit_test(test_ev_power_missing_is_not_zero),
        cmocka_unit_test(test_ev_power_bad_input),
        cmocka_unit_test(test_pcs_all_online),
        cmocka_unit_test(test_pcs_offline_is_data_not_missing),
        cmocka_unit_test(test_pcs_missing_and_stale_rows),
        cmocka_unit_test(test_pcs_bad_input),
        cmocka_unit_test(test_pcs_cap_boundary),
        cmocka_unit_test(test_pcs_count_over_cap_rejected),
        cmocka_unit_test(test_fake_deterministic_and_copied),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
