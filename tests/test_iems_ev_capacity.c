/**
 * @file test_iems_ev_capacity.c
 * @brief Behavior tests for the pure EV capacity cap and overload latch.
 *
 * Expected values come from the ticket five-column spec (A1-A10), not from a
 * run of the implementation. Cap derivation from rule 5:
 *
 *   cap = min(max_discharge_kw, bess_expected_kw)
 *         + (bess_active ? expansion_target_kw : max_grid_limit_kw)
 *   cap = max(cap, 0)
 *
 * A3: min(200, 150) + 100 = 150 + 100 = 250.
 * A4: min(200, 150) + 1000 = 150 + 1000 = 1150.
 * A7: min(-100, -50) + (-10) = -100 + (-10) = -110 -> max(-110, 0) = 0.
 *
 * The ticket's A7 parenthetical writes "-150 + -10"; rule 5 says min, and
 * min(-100, -50) is -100. Both readings floor to 0, which is what A7 asserts.
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_ev_capacity.h"

#define EPS 1e-9

typedef struct {
    double cap; /* spec-derived expected cap; NAN when no cap applies */
    double allowed;
    bool capped;
    bool overload;
    iems_ev_cap_reason_t reason;
    iems_ev_capacity_state_t next;
} expected_t;

static iems_ev_capacity_cfg_t cfg_make(double limit_kw, double discharge_kw,
                                       double expansion_kw, uint64_t delay_ms) {
    iems_ev_capacity_cfg_t cfg = {
        .max_grid_limit_kw = limit_kw,
        .max_discharge_kw = discharge_kw,
        .expansion_target_kw = expansion_kw,
        .overload_delay_ms = delay_ms,
    };
    return cfg;
}

static iems_ev_capacity_state_t state_make(bool overload, uint64_t since_ms) {
    iems_ev_capacity_state_t state = {.overload = overload, .overload_since_ms = since_ms};
    return state;
}

static iems_ev_capacity_input_t input_make(double grid_kw, double bess_expected_kw,
                                           bool bess_active, double request_kw,
                                           uint64_t now_ms) {
    iems_ev_capacity_input_t in = {
        .grid_kw = grid_kw,
        .bess_expected_kw = bess_expected_kw,
        .bess_active = bess_active,
        .pile_request_kw = request_kw,
        .now_ms = now_ms,
    };
    return in;
}

static const char *reason_name(iems_ev_cap_reason_t reason) {
    switch (reason) {
        case IEMS_EV_CAP_OK:
            return "OK";
        case IEMS_EV_CAP_OVERLOAD_LATCHED:
            return "OVERLOAD_LATCHED";
        case IEMS_EV_CAP_CAPPED:
            return "CAPPED";
        case IEMS_EV_CAP_BAD_CONFIG:
            return "BAD_CONFIG";
        default:
            return "?";
    }
}

static expected_t exp_ok(double allowed) {
    return (expected_t){NAN, allowed, false, false, IEMS_EV_CAP_OK, {false, 0u}};
}

static expected_t exp_latched(double allowed, uint64_t since_ms) {
    return (expected_t){
        NAN, allowed, false, true, IEMS_EV_CAP_OVERLOAD_LATCHED, {true, since_ms}};
}

static expected_t exp_capped(double cap, double allowed, bool capped, uint64_t since_ms) {
    return (expected_t){cap, allowed, capped, true, IEMS_EV_CAP_CAPPED, {true, since_ms}};
}

static void expect_decision(const char *tag, const iems_ev_capacity_cfg_t *cfg,
                            const iems_ev_capacity_state_t *state,
                            const iems_ev_capacity_input_t *in, expected_t exp) {
    iems_ev_capacity_decision_t d = iems_ev_capacity_evaluate(cfg, state, in);

    printf("[%s] grid=%.3f limit=%.3f since=%" PRIu64 " now=%" PRIu64
           " request=%.3f bess_active=%d -> allowed=%.3f ",
           tag, in->grid_kw, cfg->max_grid_limit_kw,
           state ? state->overload_since_ms : 0u, in->now_ms, in->pile_request_kw,
           in->bess_active ? 1 : 0, d.allowed_kw);
    if (isnan(exp.cap)) {
        printf("exp_cap=n/a ");
    } else {
        printf("exp_cap=%.3f ", exp.cap);
    }
    printf("capped=%d overload=%d reason=%s next={%d,%" PRIu64 "}\n", d.capped ? 1 : 0,
           d.overload ? 1 : 0, reason_name(d.reason), d.next_state.overload ? 1 : 0,
           d.next_state.overload_since_ms);

    assert_float_equal(d.allowed_kw, exp.allowed, EPS);
    assert_int_equal(d.capped, exp.capped);
    assert_int_equal(d.overload, exp.overload);
    assert_int_equal(d.reason, exp.reason);
    assert_int_equal(d.next_state.overload, exp.next.overload);
    assert_int_equal(d.next_state.overload_since_ms, exp.next.overload_since_ms);
}

static void expect_bad(const char *tag, const iems_ev_capacity_cfg_t *cfg,
                       const iems_ev_capacity_state_t *state,
                       const iems_ev_capacity_input_t *in,
                       iems_ev_capacity_state_t expected_next) {
    iems_ev_capacity_decision_t d = iems_ev_capacity_evaluate(cfg, state, in);

    printf("[%s] cfg=%s state=%s input=%s -> allowed=%.3f capped=%d reason=%s "
           "next={%d,%" PRIu64 "}\n",
           tag, cfg ? "set" : "NULL", state ? "set" : "NULL", in ? "set" : "NULL",
           d.allowed_kw, d.capped ? 1 : 0, reason_name(d.reason),
           d.next_state.overload ? 1 : 0, d.next_state.overload_since_ms);

    assert_float_equal(d.allowed_kw, 0.0, EPS);
    assert_true(d.capped);
    assert_int_equal(d.reason, IEMS_EV_CAP_BAD_CONFIG);
    assert_int_equal(d.overload, expected_next.overload);
    assert_int_equal(d.next_state.overload, expected_next.overload);
    assert_int_equal(d.next_state.overload_since_ms, expected_next.overload_since_ms);
}

/* A1: at or below the grid limit, including equality (strict `>`), is OK. */
static void test_a1_not_overloaded(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_input_t in = input_make(900.0, 150.0, true, 500.0, 6000u);

    expect_decision("A1", &cfg, NULL, &in, exp_ok(500.0));

    in.grid_kw = 1000.0;
    expect_decision("A1 grid==limit", &cfg, NULL, &in, exp_ok(500.0));

    in.grid_kw = 900.0;
    in.pile_request_kw = -5.0;
    expect_decision("A1 negative request", &cfg, NULL, &in, exp_ok(0.0));
}

/* A2: the first overload tick latches once; continued overload keeps it. */
static void test_a2_first_overload_latches(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_input_t in = input_make(1100.0, 150.0, true, 500.0, 1000u);

    expect_decision("A2", &cfg, NULL, &in, exp_latched(500.0, 1000u));

    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    in.now_ms = 3000u;
    expect_decision("A2 no refresh", &cfg, &latched, &in, exp_latched(500.0, 1000u));

    in.now_ms = 2000u;
    expect_decision("A2 NULL state is zero", &cfg, NULL, &in, exp_latched(500.0, 2000u));

    in.now_ms = 0u;
    expect_decision("A2 latch at now=0", &cfg, NULL, &in, exp_latched(500.0, 0u));
}

/* A3: 4999 ms after the edge still waits; 5000 ms caps. Delay 0 caps now. */
static void test_a3_delay_boundary(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    iems_ev_capacity_input_t in = input_make(1100.0, 150.0, true, 500.0, 5999u);

    expect_decision("A3 now=5999", &cfg, &latched, &in, exp_latched(500.0, 1000u));

    in.now_ms = 6000u;
    expect_decision("A3 now=6000", &cfg, &latched, &in, exp_capped(250.0, 250.0, true, 1000u));

    in.now_ms = 5000u;
    expect_decision("A3 now=5000", &cfg, &latched, &in, exp_latched(500.0, 1000u));

    iems_ev_capacity_cfg_t immediate = cfg_make(1000.0, 200.0, 100.0, 0u);
    in.now_ms = 1000u;
    expect_decision("A3 delay 0 first tick", &immediate, NULL, &in,
                    exp_capped(250.0, 250.0, true, 1000u));
}

/* A4: BESS not expanding adds the grid limit, not the expansion target. */
static void test_a4_bess_inactive_cap(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    iems_ev_capacity_input_t in = input_make(1100.0, 150.0, false, 500.0, 6000u);

    expect_decision("A4 request 500", &cfg, &latched, &in,
                    exp_capped(1150.0, 500.0, false, 1000u));

    in.pile_request_kw = 1150.0;
    expect_decision("A4 request==cap", &cfg, &latched, &in,
                    exp_capped(1150.0, 1150.0, false, 1000u));

    in.pile_request_kw = 1200.0;
    expect_decision("A4 request 1200", &cfg, &latched, &in,
                    exp_capped(1150.0, 1150.0, true, 1000u));
}

/* A5: a non-overload tick clears the latch and its timestamp. */
static void test_a5_grid_fall_clears_latch(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    iems_ev_capacity_input_t in = input_make(900.0, 150.0, true, 700.0, 6000u);

    expect_decision("A5 grid=900", &cfg, &latched, &in, exp_ok(700.0));

    in.grid_kw = 1000.0;
    expect_decision("A5 grid==limit", &cfg, &latched, &in, exp_ok(700.0));

    in.grid_kw = 500.0;
    in.pile_request_kw = -3.0;
    expect_decision("A5 negative request", &cfg, &latched, &in, exp_ok(0.0));
}

/* A6: request clamp boundaries; capped uses strict `>`. */
static void test_a6_request_clamp_boundaries(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    iems_ev_capacity_input_t in = input_make(1100.0, 150.0, true, -20.0, 6000u);

    expect_decision("A6 request=-20", &cfg, &latched, &in,
                    exp_capped(250.0, 0.0, false, 1000u));

    in.pile_request_kw = 0.0;
    expect_decision("A6 request=0", &cfg, &latched, &in,
                    exp_capped(250.0, 0.0, false, 1000u));

    in.pile_request_kw = 250.0;
    expect_decision("A6 request=cap", &cfg, &latched, &in,
                    exp_capped(250.0, 250.0, false, 1000u));

    in.pile_request_kw = 250.001;
    expect_decision("A6 request=cap+0.001", &cfg, &latched, &in,
                    exp_capped(250.0, 250.0, true, 1000u));
}

/* A7: negative cap floors at 0 before the request clamp. */
static void test_a7_negative_cap_floors_at_zero(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, -100.0, -10.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    iems_ev_capacity_input_t in = input_make(1100.0, -50.0, true, 10.0, 6000u);

    expect_decision("A7 cap floors at 0", &cfg, &latched, &in,
                    exp_capped(0.0, 0.0, true, 1000u));

    in.pile_request_kw = 0.0;
    expect_decision("A7 zero request", &cfg, &latched, &in,
                    exp_capped(0.0, 0.0, false, 1000u));
}

/* A8: NULL cfg/in and every non-finite double are BAD_CONFIG, state intact. */
static void test_a8_bad_config(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1234u);
    iems_ev_capacity_state_t zero = state_make(false, 0u);
    iems_ev_capacity_input_t in = input_make(1100.0, 150.0, true, 500.0, 6000u);

    expect_bad("A8 cfg NULL", NULL, &latched, &in, latched);
    expect_bad("A8 input NULL", &cfg, &latched, NULL, latched);
    expect_bad("A8 both NULL", NULL, &latched, NULL, latched);
    expect_bad("A8 state NULL", NULL, NULL, &in, zero);

    iems_ev_capacity_cfg_t bad_cfg = cfg_make(NAN, 200.0, 100.0, 5000u);
    expect_bad("A8 limit NaN", &bad_cfg, &latched, &in, latched);
    bad_cfg = cfg_make(1000.0, INFINITY, 100.0, 5000u);
    expect_bad("A8 discharge +Inf", &bad_cfg, &latched, &in, latched);
    bad_cfg = cfg_make(1000.0, 200.0, -INFINITY, 5000u);
    expect_bad("A8 expansion -Inf", &bad_cfg, &latched, &in, latched);

    iems_ev_capacity_input_t bad_in = input_make(NAN, 150.0, true, 500.0, 6000u);
    expect_bad("A8 grid NaN", &cfg, &latched, &bad_in, latched);
    bad_in = input_make(1100.0, INFINITY, true, 500.0, 6000u);
    expect_bad("A8 bess +Inf", &cfg, &latched, &bad_in, latched);
    bad_in = input_make(1100.0, 150.0, true, -INFINITY, 6000u);
    expect_bad("A8 request -Inf", &cfg, &latched, &bad_in, latched);

    in.now_ms = 7000u;
    expect_decision("A8 valid after bad", &cfg, &latched, &in,
                    exp_capped(250.0, 250.0, true, 1234u));
}

/* A9: a backwards clock neither caps nor clears the latch. */
static void test_a9_clock_backwards(void **state) {
    (void)state;
    iems_ev_capacity_cfg_t cfg = cfg_make(1000.0, 200.0, 100.0, 5000u);
    iems_ev_capacity_state_t latched = state_make(true, 1000u);
    iems_ev_capacity_input_t in = input_make(1100.0, 150.0, true, 600.0, 500u);

    expect_decision("A9 now<since", &cfg, &latched, &in, exp_latched(600.0, 1000u));

    iems_ev_capacity_cfg_t immediate = cfg_make(1000.0, 200.0, 100.0, 0u);
    expect_decision("A9 now<since delay 0", &immediate, &latched, &in,
                    exp_latched(600.0, 1000u));
}

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 2685821657736338717ULL;
}

static double rng_double(double lo, double hi) {
    double unit = (double)(rng_next() >> 11) / (double)(1ULL << 53);
    return lo + (hi - lo) * unit;
}

static uint64_t rng_span(uint64_t max_exclusive) {
    return rng_next() % max_exclusive;
}

/* A10: 10k random ticks against the spec invariants. */
static void test_a10_invariants_random_10k(void **state) {
    (void)state;
    iems_ev_capacity_state_t carried = state_make(false, 0u);
    uint64_t now = 0u;
    unsigned violations_bounds = 0;
    unsigned violations_capped = 0;
    unsigned violations_latch = 0;
    unsigned violations_clear = 0;
    unsigned violations_reason = 0;
    unsigned capped_ticks = 0;
    unsigned latched_ticks = 0;
    unsigned backwards_ticks = 0;

    for (int tick = 0; tick < 10000; tick++) {
        iems_ev_capacity_cfg_t cfg = {
            .max_grid_limit_kw = rng_double(500.0, 1500.0),
            .max_discharge_kw = rng_double(-200.0, 400.0),
            .expansion_target_kw = rng_double(-50.0, 300.0),
            .overload_delay_ms = rng_next() % 10000u,
        };
        if (carried.overload && now > 6000u && rng_next() % 10u == 0u) {
            now -= rng_span(6000u);
        } else {
            now += rng_span(1000u);
        }
        iems_ev_capacity_input_t in = {
            .grid_kw = rng_double(0.0, 2000.0),
            .bess_expected_kw = rng_double(-200.0, 400.0),
            .bess_active = (rng_next() & 1u) != 0u,
            .pile_request_kw = rng_double(-100.0, 2000.0),
            .now_ms = now,
        };

        iems_ev_capacity_decision_t d = iems_ev_capacity_evaluate(&cfg, &carried, &in);

        double request = in.pile_request_kw > 0.0 ? in.pile_request_kw : 0.0;
        double cap = fmin(cfg.max_discharge_kw, in.bess_expected_kw) +
                     (in.bess_active ? cfg.expansion_target_kw : cfg.max_grid_limit_kw);
        if (cap < 0.0) cap = 0.0;
        bool over = in.grid_kw > cfg.max_grid_limit_kw;
        uint64_t since = carried.overload ? carried.overload_since_ms : 0u;
        if (over && !carried.overload) since = in.now_ms;
        bool elapsed =
            over && in.now_ms >= since && in.now_ms - since >= cfg.overload_delay_ms;
        bool want_capped = over && elapsed && request > cap;

        if (d.allowed_kw < 0.0 || d.allowed_kw > request) violations_bounds++;
        if (!d.capped && fabs(d.allowed_kw - request) > EPS) violations_bounds++;
        if (d.capped && fabs(d.allowed_kw - cap) > EPS) violations_bounds++;
        if (d.capped != want_capped) violations_capped++;
        iems_ev_capacity_state_t want_next = {over, over ? since : 0u};
        if (d.next_state.overload != want_next.overload ||
            d.next_state.overload_since_ms != want_next.overload_since_ms) {
            violations_latch++;
        }
        if (!over && (d.next_state.overload || d.next_state.overload_since_ms != 0u)) {
            violations_clear++;
        }
        iems_ev_cap_reason_t want_reason =
            !over ? IEMS_EV_CAP_OK
                  : (elapsed ? IEMS_EV_CAP_CAPPED : IEMS_EV_CAP_OVERLOAD_LATCHED);
        if (d.reason != want_reason) violations_reason++;

        capped_ticks += d.capped ? 1u : 0u;
        latched_ticks += d.overload ? 1u : 0u;
        backwards_ticks += (over && in.now_ms < since) ? 1u : 0u;
        carried = d.next_state;
    }

    printf("[A10] property 10k: capped=%u latched=%u backwards=%u violations "
           "bounds=%u capped=%u latch=%u clear=%u reason=%u\n",
           capped_ticks, latched_ticks, backwards_ticks, violations_bounds,
           violations_capped, violations_latch, violations_clear, violations_reason);

    assert_int_equal(violations_bounds, 0);
    assert_int_equal(violations_capped, 0);
    assert_int_equal(violations_latch, 0);
    assert_int_equal(violations_clear, 0);
    assert_int_equal(violations_reason, 0);
    assert_true(capped_ticks > 0u);
    assert_true(latched_ticks > 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_not_overloaded),
        cmocka_unit_test(test_a2_first_overload_latches),
        cmocka_unit_test(test_a3_delay_boundary),
        cmocka_unit_test(test_a4_bess_inactive_cap),
        cmocka_unit_test(test_a5_grid_fall_clears_latch),
        cmocka_unit_test(test_a6_request_clamp_boundaries),
        cmocka_unit_test(test_a7_negative_cap_floors_at_zero),
        cmocka_unit_test(test_a8_bad_config),
        cmocka_unit_test(test_a9_clock_backwards),
        cmocka_unit_test(test_a10_invariants_random_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
