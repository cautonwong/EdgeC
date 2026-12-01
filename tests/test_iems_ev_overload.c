/**
 * @file test_iems_ev_overload.c
 * @brief Behavior tests for the pure EV overload latch and recovery.
 *
 * Expected values come from the ticket five-column spec (A1-A10), not from a
 * run of the implementation. Hand derivations that pin the numbers:
 *
 * A3: latch edge at 1000, enter delay 3000 -> 1000 + 3000 = 4000 is the first
 *     ACTIVE tick; 3999 is 2999 ms after the edge, still PENDING.
 * A4: last overload tick 1000, recover delay 5000 -> 1000 + 5000 = 6000 is
 *     the first tick that clears active; 5999 is 4999 ms, still RECOVERING.
 * A5: overload ticks at 2000 and 4000 move last_over to 4000, so the first
 *     recovery tick is 9000, not 6000 or 7000.
 *
 * The live v3 behavior is ChargingPilesControl_OverloadCheck
 * (src/ems/strategy/strategy_chargingpile.c:558-608). The old cap at
 * :499-557 is `#if 0` dead code and has no expectations here.
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_ev_overload.h"

#define THRESHOLD_KW 1000.0
#define ENTER_MS 3000u
#define RECOVER_MS 5000u

typedef struct {
    bool active;
    bool latched;
    iems_ev_overload_reason_t reason;
    iems_ev_overload_state_t next;
} expected_t;

static iems_ev_overload_cfg_t cfg_make(double threshold_kw, uint64_t enter_ms,
                                       uint64_t recover_ms) {
    iems_ev_overload_cfg_t cfg = {
        .grid_threshold_kw = threshold_kw,
        .enter_delay_ms = enter_ms,
        .recover_delay_ms = recover_ms,
    };
    return cfg;
}

static iems_ev_overload_state_t state_make(bool latched, uint64_t since_ms, bool active,
                                           uint64_t last_over_ms) {
    iems_ev_overload_state_t state = {
        .latched = latched,
        .since_ms = since_ms,
        .active = active,
        .last_over_ms = last_over_ms,
    };
    return state;
}

static iems_ev_overload_input_t input_make(double grid_kw, uint64_t now_ms) {
    iems_ev_overload_input_t in = {.grid_kw = grid_kw, .now_ms = now_ms};
    return in;
}

static const char *reason_name(iems_ev_overload_reason_t reason) {
    switch (reason) {
        case IEMS_EV_OVERLOAD_OK:
            return "OK";
        case IEMS_EV_OVERLOAD_PENDING:
            return "PENDING";
        case IEMS_EV_OVERLOAD_ACTIVE:
            return "ACTIVE";
        case IEMS_EV_OVERLOAD_RECOVERING:
            return "RECOVERING";
        case IEMS_EV_OVERLOAD_BAD_CONFIG:
            return "BAD_CONFIG";
        default:
            return "?";
    }
}

static void print_state(const iems_ev_overload_state_t *state) {
    if (!state) {
        printf("NULL");
        return;
    }
    printf("{latched=%d since=%" PRIu64 " active=%d last_over=%" PRIu64 "}",
           state->latched ? 1 : 0, state->since_ms, state->active ? 1 : 0,
           state->last_over_ms);
}

static void expect_decision(const char *tag, const iems_ev_overload_cfg_t *cfg,
                            const iems_ev_overload_state_t *state,
                            const iems_ev_overload_input_t *in, expected_t exp) {
    iems_ev_overload_decision_t d = iems_ev_overload_evaluate(cfg, state, in);

    printf("[%s] grid=%.3f thr=%.3f in=", tag, in->grid_kw, cfg->grid_threshold_kw);
    print_state(state);
    printf(" now=%" PRIu64 " -> active=%d latched=%d reason=%s next=", in->now_ms,
           d.active ? 1 : 0, d.latched ? 1 : 0, reason_name(d.reason));
    print_state(&d.next_state);
    printf("\n");

    assert_int_equal(d.active, exp.active);
    assert_int_equal(d.latched, exp.latched);
    assert_int_equal(d.reason, exp.reason);
    assert_int_equal(d.next_state.latched, exp.next.latched);
    assert_int_equal(d.next_state.since_ms, exp.next.since_ms);
    assert_int_equal(d.next_state.active, exp.next.active);
    assert_int_equal(d.next_state.last_over_ms, exp.next.last_over_ms);
}

static void expect_bad(const char *tag, const iems_ev_overload_cfg_t *cfg,
                       const iems_ev_overload_state_t *state,
                       const iems_ev_overload_input_t *in,
                       iems_ev_overload_state_t expected_next) {
    iems_ev_overload_decision_t d = iems_ev_overload_evaluate(cfg, state, in);

    printf("[%s] cfg=%s state=%s input=%s -> active=%d latched=%d reason=%s next=", tag,
           cfg ? "set" : "NULL", state ? "set" : "NULL", in ? "set" : "NULL",
           d.active ? 1 : 0, d.latched ? 1 : 0, reason_name(d.reason));
    print_state(&d.next_state);
    printf("\n");

    assert_false(d.active);
    assert_int_equal(d.reason, IEMS_EV_OVERLOAD_BAD_CONFIG);
    assert_int_equal(d.latched, expected_next.latched);
    assert_int_equal(d.next_state.latched, expected_next.latched);
    assert_int_equal(d.next_state.since_ms, expected_next.since_ms);
    assert_int_equal(d.next_state.active, expected_next.active);
    assert_int_equal(d.next_state.last_over_ms, expected_next.last_over_ms);
}

/* A1: below the threshold neither latches nor activates. */
static void test_a1_not_overloaded(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t zero = state_make(false, 0u, false, 0u);
    iems_ev_overload_input_t in = input_make(900.0, 6000u);
    expect_decision("A1", &cfg, &zero, &in,
                    (expected_t){false, false, IEMS_EV_OVERLOAD_OK, zero});
}

/* A2: equality overloads and latches; 2999 ms after the edge is PENDING. */
static void test_a2_first_overload_latches(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t zero = state_make(false, 0u, false, 0u);
    iems_ev_overload_input_t first = input_make(1000.0, 1000u);
    expect_decision("A2-edge", &cfg, &zero, &first,
                    (expected_t){false, true, IEMS_EV_OVERLOAD_PENDING,
                                 state_make(true, 1000u, false, 1000u)});

    iems_ev_overload_state_t latched = state_make(true, 1000u, false, 1000u);
    iems_ev_overload_input_t before = input_make(1000.0, 3999u);
    expect_decision("A2-2999ms", &cfg, &latched, &before,
                    (expected_t){false, true, IEMS_EV_OVERLOAD_PENDING,
                                 state_make(true, 1000u, false, 3999u)});
}

/* A3: exactly 3000 ms after the latch edge enters; latched drops, active sets. */
static void test_a3_enter_boundary(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t latched = state_make(true, 1000u, false, 3999u);
    iems_ev_overload_input_t at_edge = input_make(1000.0, 4000u);
    expect_decision("A3-3000ms", &cfg, &latched, &at_edge,
                    (expected_t){true, false, IEMS_EV_OVERLOAD_ACTIVE,
                                 state_make(false, 1000u, true, 4000u)});
}

/* A4: recovery is measured from last_over; 5999 recovering, 6000 clears. */
static void test_a4_recover_boundary(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t active = state_make(false, 0u, true, 1000u);
    iems_ev_overload_input_t before = input_make(900.0, 5999u);
    expect_decision("A4-4999ms", &cfg, &active, &before,
                    (expected_t){true, false, IEMS_EV_OVERLOAD_RECOVERING,
                                 state_make(false, 0u, true, 1000u)});

    iems_ev_overload_input_t at_edge = input_make(900.0, 6000u);
    expect_decision("A4-5000ms", &cfg, &active, &at_edge,
                    (expected_t){false, false, IEMS_EV_OVERLOAD_OK,
                                 state_make(false, 0u, false, 1000u)});
}

/* A5: every overload tick renews last_over, so recovery starts from 4000. */
static void test_a5_last_over_renewal(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t active = state_make(false, 0u, true, 1000u);

    iems_ev_overload_input_t over1 = input_make(1100.0, 2000u);
    expect_decision("A5-over-2000", &cfg, &active, &over1,
                    (expected_t){true, true, IEMS_EV_OVERLOAD_ACTIVE,
                                 state_make(true, 2000u, true, 2000u)});

    iems_ev_overload_state_t relatched = state_make(true, 2000u, true, 2000u);
    iems_ev_overload_input_t over2 = input_make(1100.0, 4000u);
    expect_decision("A5-over-4000", &cfg, &relatched, &over2,
                    (expected_t){true, true, IEMS_EV_OVERLOAD_ACTIVE,
                                 state_make(true, 2000u, true, 4000u)});

    iems_ev_overload_state_t renewed = state_make(true, 2000u, true, 4000u);
    iems_ev_overload_input_t before = input_make(900.0, 8999u);
    expect_decision("A5-8999", &cfg, &renewed, &before,
                    (expected_t){true, false, IEMS_EV_OVERLOAD_RECOVERING,
                                 state_make(false, 2000u, true, 4000u)});

    iems_ev_overload_input_t at_edge = input_make(900.0, 9000u);
    expect_decision("A5-9000", &cfg, &renewed, &at_edge,
                    (expected_t){false, false, IEMS_EV_OVERLOAD_OK,
                                 state_make(false, 2000u, false, 4000u)});
}

/* A6: an overload inside the recover window renews last_over and re-latches. */
static void test_a6_reoverload_before_recovery(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t active = state_make(false, 0u, true, 1000u);

    iems_ev_overload_input_t below = input_make(900.0, 3000u);
    expect_decision("A6-below", &cfg, &active, &below,
                    (expected_t){true, false, IEMS_EV_OVERLOAD_RECOVERING,
                                 state_make(false, 0u, true, 1000u)});

    iems_ev_overload_state_t recovering = state_make(false, 0u, true, 1000u);
    iems_ev_overload_input_t back_over = input_make(1100.0, 4000u);
    expect_decision("A6-back-over", &cfg, &recovering, &back_over,
                    (expected_t){true, true, IEMS_EV_OVERLOAD_ACTIVE,
                                 state_make(true, 4000u, true, 4000u)});

    iems_ev_overload_state_t relatched = state_make(true, 4000u, true, 4000u);
    iems_ev_overload_input_t before = input_make(900.0, 8999u);
    expect_decision("A6-8999", &cfg, &relatched, &before,
                    (expected_t){true, false, IEMS_EV_OVERLOAD_RECOVERING,
                                 state_make(false, 4000u, true, 4000u)});

    iems_ev_overload_input_t at_edge = input_make(900.0, 9000u);
    expect_decision("A6-9000", &cfg, &relatched, &at_edge,
                    (expected_t){false, false, IEMS_EV_OVERLOAD_OK,
                                 state_make(false, 4000u, false, 4000u)});
}

/* A7: 999.999 is below; 1000.000 overloads. */
static void test_a7_strict_boundary(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t zero = state_make(false, 0u, false, 0u);

    iems_ev_overload_input_t below = input_make(999.999, 5000u);
    expect_decision("A7-below", &cfg, &zero, &below,
                    (expected_t){false, false, IEMS_EV_OVERLOAD_OK, zero});

    iems_ev_overload_input_t equal = input_make(1000.0, 5000u);
    expect_decision("A7-equal", &cfg, &zero, &equal,
                    (expected_t){false, true, IEMS_EV_OVERLOAD_PENDING,
                                 state_make(true, 5000u, false, 5000u)});
}

/* A8: backwards clocks neither enter nor recover; the active branch clears. */
static void test_a8_clock_backwards(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);

    iems_ev_overload_state_t latched = state_make(true, 1000u, false, 0u);
    iems_ev_overload_input_t back_over = input_make(1500.0, 500u);
    expect_decision("A8-enter-backwards", &cfg, &latched, &back_over,
                    (expected_t){false, true, IEMS_EV_OVERLOAD_PENDING,
                                 state_make(true, 1000u, false, 500u)});

    iems_ev_overload_state_t active = state_make(false, 0u, true, 1000u);
    iems_ev_overload_input_t back_below = input_make(900.0, 500u);
    expect_decision("A8-recover-backwards", &cfg, &active, &back_below,
                    (expected_t){true, false, IEMS_EV_OVERLOAD_RECOVERING,
                                 state_make(false, 0u, true, 1000u)});

    iems_ev_overload_state_t active_latched = state_make(true, 1000u, true, 0u);
    expect_decision("A8-active-backwards", &cfg, &active_latched, &back_over,
                    (expected_t){true, true, IEMS_EV_OVERLOAD_ACTIVE,
                                 state_make(true, 1000u, true, 500u)});
}

/* A9: invalid input is BAD_CONFIG, active false, next_state unchanged. */
static void test_a9_bad_config(void **state) {
    (void)state;
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t zero = state_make(false, 0u, false, 0u);
    iems_ev_overload_input_t valid_in = input_make(1000.0, 1000u);

    expect_bad("A9-null-cfg", NULL, &zero, &valid_in, zero);

    iems_ev_overload_state_t hot = state_make(true, 1000u, true, 1000u);
    expect_bad("A9-null-input", &cfg, &hot, NULL, hot);

    iems_ev_overload_input_t nan_grid = input_make(NAN, 1000u);
    expect_bad("A9-nan-grid", &cfg, &hot, &nan_grid, hot);

    iems_ev_overload_input_t inf_grid = input_make(INFINITY, 1000u);
    expect_bad("A9-inf-grid", &cfg, &hot, &inf_grid, hot);

    iems_ev_overload_cfg_t nan_threshold = cfg_make(NAN, ENTER_MS, RECOVER_MS);
    expect_bad("A9-nan-threshold", &nan_threshold, &hot, &valid_in, hot);

    iems_ev_overload_cfg_t inf_threshold = cfg_make(INFINITY, ENTER_MS, RECOVER_MS);
    expect_bad("A9-inf-threshold", &inf_threshold, &hot, &valid_in, hot);

    iems_ev_overload_input_t over = input_make(1000.0, 1000u);
    expect_decision("A9-null-state-over", &cfg, NULL, &over,
                    (expected_t){false, true, IEMS_EV_OVERLOAD_PENDING,
                                 state_make(true, 1000u, false, 1000u)});

    iems_ev_overload_input_t under = input_make(900.0, 1000u);
    expect_decision("A9-null-state-under", &cfg, NULL, &under,
                    (expected_t){false, false, IEMS_EV_OVERLOAD_OK, zero});

    iems_ev_overload_input_t bad_grid = input_make(NAN, 1000u);
    expect_bad("A9-null-state-bad", &cfg, NULL, &bad_grid, zero);
}

/* Spec-derived reference for A10: the same rules, written from the ticket. */
static iems_ev_overload_state_t ref_evaluate(const iems_ev_overload_cfg_t *cfg,
                                             const iems_ev_overload_state_t *state,
                                             double grid_kw, uint64_t now_ms,
                                             iems_ev_overload_reason_t *reason) {
    iems_ev_overload_state_t st = *state;

    if (grid_kw >= cfg->grid_threshold_kw) {
        st.last_over_ms = now_ms;
        if (!st.latched) {
            st.latched = true;
            st.since_ms = now_ms;
        }
        if (now_ms >= st.since_ms && now_ms - st.since_ms >= cfg->enter_delay_ms) {
            st.latched = false;
            st.active = true;
        }
        *reason = st.active ? IEMS_EV_OVERLOAD_ACTIVE : IEMS_EV_OVERLOAD_PENDING;
    } else {
        st.latched = false;
        if (st.active && now_ms >= st.last_over_ms &&
            now_ms - st.last_over_ms >= cfg->recover_delay_ms) {
            st.active = false;
        }
        *reason = st.active ? IEMS_EV_OVERLOAD_RECOVERING : IEMS_EV_OVERLOAD_OK;
    }
    return st;
}

static uint64_t rng_next(uint64_t *state) {
    uint64_t x = *state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

/* A10: 10k random ticks, boundaries and backwards clocks, zero violations. */
static void test_a10_property_10k(void **state) {
    (void)state;
    static const double grids[] = {900.0, 999.999, 1000.0, 1000.001, 1100.0, 2000.0};
    iems_ev_overload_cfg_t cfg = cfg_make(THRESHOLD_KW, ENTER_MS, RECOVER_MS);
    iems_ev_overload_state_t carried = state_make(false, 0u, false, 0u);
    uint64_t rng = 0x5eed1234u;
    uint64_t now = 0u;

    int violations_state = 0;
    int violations_reason = 0;
    int violations_active = 0;
    int violations_latch = 0;
    int violations_last_over = 0;
    unsigned active_ticks = 0;
    unsigned backwards_ticks = 0;

    for (unsigned i = 0; i < 10000u; i++) {
        if (i > 0u) {
            uint64_t step = rng_next(&rng) % 2001u;
            if ((rng_next(&rng) % 10u) == 0u) {
                uint64_t back = rng_next(&rng) % 3001u;
                now = now > back ? now - back : 0u;
                backwards_ticks++;
            } else {
                now += step;
            }
        }
        double grid = grids[rng_next(&rng) % (sizeof(grids) / sizeof(grids[0]))];
        iems_ev_overload_input_t in = input_make(grid, now);

        iems_ev_overload_reason_t want_reason = IEMS_EV_OVERLOAD_OK;
        iems_ev_overload_state_t want = ref_evaluate(&cfg, &carried, grid, now, &want_reason);
        iems_ev_overload_decision_t d = iems_ev_overload_evaluate(&cfg, &carried, &in);
        bool overload = grid >= cfg.grid_threshold_kw;

        printf("[A10 %u] grid=%.3f thr=%.3f in=", i, grid, cfg.grid_threshold_kw);
        print_state(&carried);
        printf(" now=%" PRIu64 " -> active=%d latched=%d reason=%s next=", now,
               d.active ? 1 : 0, d.latched ? 1 : 0, reason_name(d.reason));
        print_state(&d.next_state);
        printf("\n");

        if (d.next_state.latched != want.latched || d.next_state.since_ms != want.since_ms ||
            d.next_state.active != want.active ||
            d.next_state.last_over_ms != want.last_over_ms) {
            violations_state++;
        }
        if (d.reason != want_reason) {
            violations_reason++;
        }
        if (overload && d.next_state.last_over_ms != now) {
            violations_last_over++;
        }
        if (!overload && d.next_state.last_over_ms != carried.last_over_ms) {
            violations_last_over++;
        }
        if (!carried.active && d.next_state.active &&
            (!overload || d.next_state.latched)) {
            violations_active++;
        }
        if (carried.active && !d.next_state.active &&
            (overload || now < carried.last_over_ms ||
             now - carried.last_over_ms < cfg.recover_delay_ms)) {
            violations_active++;
        }
        if (!carried.latched && d.next_state.latched && !overload) {
            violations_latch++;
        }
        if (carried.latched && !d.next_state.latched && overload &&
            !(now >= carried.since_ms && now - carried.since_ms >= cfg.enter_delay_ms)) {
            violations_latch++;
        }
        if (carried.latched && d.next_state.latched && !overload) {
            violations_latch++;
        }
        if (d.active != d.next_state.active || d.latched != d.next_state.latched) {
            violations_state++;
        }
        if (d.next_state.active) {
            active_ticks++;
        }
        carried = d.next_state;
    }

    printf("[A10] property 10k: active_ticks=%u backwards_ticks=%u violations "
           "state=%d reason=%d active=%d latch=%d last_over=%d\n",
           active_ticks, backwards_ticks, violations_state, violations_reason,
           violations_active, violations_latch, violations_last_over);

    assert_int_equal(violations_state, 0);
    assert_int_equal(violations_reason, 0);
    assert_int_equal(violations_active, 0);
    assert_int_equal(violations_latch, 0);
    assert_int_equal(violations_last_over, 0);
    assert_true(active_ticks > 0u);
    assert_true(backwards_ticks > 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_not_overloaded),
        cmocka_unit_test(test_a2_first_overload_latches),
        cmocka_unit_test(test_a3_enter_boundary),
        cmocka_unit_test(test_a4_recover_boundary),
        cmocka_unit_test(test_a5_last_over_renewal),
        cmocka_unit_test(test_a6_reoverload_before_recovery),
        cmocka_unit_test(test_a7_strict_boundary),
        cmocka_unit_test(test_a8_clock_backwards),
        cmocka_unit_test(test_a9_bad_config),
        cmocka_unit_test(test_a10_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
