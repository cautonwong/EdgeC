/**
 * @file test_iems_ev_trigger.c
 * @brief P5-03c behavior tests for the pure EV INACTIVE trigger.
 *
 * Expected values are derived from the ticket five-column spec and v3
 * strategy_chargingpile.c:648-690, never from a run of the implementation:
 *   A3: floor((1000 - 800) * 1.0) = 200, min(200, 500) = 200
 *   A5: floor((1000 - 1200) * 1.0) = -200, min(-200, 500) = -200,
 *       deliberate floor at 0 -> 0
 *   A4: floor((1500 - 900) * 1.0) = 600, min(600, 500) = 500
 *   A6: ratio 0.5 stays 0.5 -> 200 * 0.5 = 100; 0, 1.5 and -3 clamp to 1.0
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_ev_trigger.h"

#define EV_MIN 50.0
#define EV_MAX 500.0
#define EV_DELAY_MS ((uint64_t)IEMS_EV_TRIGGER_DEFAULT_DELAY_MS)
#define CLOSE 1e-9

static iems_ev_trigger_cfg_t cfg_default(void) {
    iems_ev_trigger_cfg_t cfg = {0};
    cfg.min_limit_kw = EV_MIN;
    cfg.max_limit_kw = EV_MAX;
    cfg.ratio = 1.0;
    cfg.trigger_delay_ms = EV_DELAY_MS;
    return cfg;
}

static iems_ev_trigger_input_t input(double cp, double grid, double threshold, uint64_t now) {
    iems_ev_trigger_input_t in = {0};
    in.cp_current_kw = cp;
    in.grid_kw = grid;
    in.grid_threshold_kw = threshold;
    in.now_ms = now;
    return in;
}

static iems_ev_trigger_decision_t step(const char *tag, const iems_ev_trigger_cfg_t *cfg,
                                       const iems_ev_trigger_state_t *state,
                                       iems_ev_trigger_input_t in) {
    iems_ev_trigger_decision_t d = iems_ev_trigger_evaluate(cfg, state, &in);
    printf("%s cp=%.3f grid=%.3f threshold=%.3f now=%" PRIu64
           " state={active=%d trigger=%d since=%" PRIu64
           "} -> status=%d target=%.3f active=%d trigger=%d reason=%d since=%" PRIu64 "\n",
           tag, in.cp_current_kw, in.grid_kw, in.grid_threshold_kw, in.now_ms, state->active,
           state->trigger, state->trigger_since_ms, (int)d.status, d.target_kw, d.active,
           d.trigger, (int)d.reason, d.next_state.trigger_since_ms);
    return d;
}

static void assert_close(double actual, double expected) {
    assert_true(fabs(actual - expected) < CLOSE);
}

static void test_idle(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {0};
    iems_ev_trigger_decision_t d = step("A1", &cfg, &state, input(0.0, 800.0, 1000.0, 0));

    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_IDLE);
    assert_false(d.active);
    assert_false(d.trigger);
    assert_close(d.target_kw, EV_MIN);
    assert_false(d.next_state.active);
    assert_false(d.next_state.trigger);
    assert_int_equal(d.next_state.trigger_since_ms, 0);

    /* A NULL state is the zero state. */
    iems_ev_trigger_input_t in = input(0.0, 800.0, 1000.0, 0);
    iems_ev_trigger_decision_t null_state = iems_ev_trigger_evaluate(&cfg, NULL, &in);
    assert_int_equal(null_state.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(null_state.reason, IEMS_EV_TRIGGER_IDLE);
    assert_close(null_state.target_kw, EV_MIN);
    assert_int_equal(null_state.next_state.trigger_since_ms, 0);
}

static void test_vehicle_arrival(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {0};
    iems_ev_trigger_decision_t d = step("A2", &cfg, &state, input(1.5, 800.0, 1000.0, 1000));

    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_WAITING);
    assert_false(d.active);
    assert_true(d.trigger);
    assert_close(d.target_kw, 0.0);
    assert_true(d.next_state.trigger);
    assert_false(d.next_state.active);
    assert_int_equal(d.next_state.trigger_since_ms, 1000);
}

static void test_trigger_boundary(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {false, true, 1000};

    iems_ev_trigger_decision_t d = step("A3-2999", &cfg, &state, input(1.5, 800.0, 1000.0, 2999));
    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_WAITING);
    assert_false(d.active);
    assert_true(d.trigger);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.trigger_since_ms, 1000);

    d = step("A3-3000", &cfg, &state, input(1.5, 800.0, 1000.0, 3000));
    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_true(d.active);
    assert_false(d.trigger);
    assert_true(d.next_state.active);
    assert_false(d.next_state.trigger);
    assert_close(d.target_kw, 200.0);
    /* The latch still holds its first edge time; active makes it irrelevant. */
    assert_int_equal(d.next_state.trigger_since_ms, 1000);
}

static void test_max_clamp(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {false, true, 0};
    iems_ev_trigger_decision_t d = step("A4", &cfg, &state, input(1.5, 900.0, 1500.0, 2000));

    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 500.0);
    assert_true(d.next_state.active);
    assert_false(d.next_state.trigger);
}

static void test_negative_adjust(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {false, true, 0};
    iems_ev_trigger_decision_t d = step("A5", &cfg, &state, input(1.5, 1200.0, 1000.0, 2000));

    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 0.0);
    assert_true(d.next_state.active);
    assert_false(d.next_state.trigger);
}

static void test_ratio_clamp(void **unused) {
    (void)unused;
    iems_ev_trigger_state_t state = {false, true, 0};
    iems_ev_trigger_input_t in = input(1.5, 800.0, 1000.0, 2000);

    iems_ev_trigger_cfg_t cfg = cfg_default();
    cfg.ratio = 0.5;
    iems_ev_trigger_decision_t d = step("A6-0.5", &cfg, &state, in);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 100.0);

    cfg.ratio = 0.0;
    d = step("A6-0", &cfg, &state, in);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 200.0);

    cfg.ratio = 1.5;
    d = step("A6-1.5", &cfg, &state, in);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 200.0);

    cfg.ratio = -3.0;
    d = step("A6--3", &cfg, &state, in);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_TRIGGERED);
    assert_close(d.target_kw, 200.0);
}

static void test_bad_config(void **unused) {
    (void)unused;
    iems_ev_trigger_state_t state = {false, true, 1000};
    iems_ev_trigger_input_t in = input(1.5, 800.0, 1000.0, 3000);

    iems_ev_trigger_cfg_t cfg = cfg_default();
    cfg.max_limit_kw = 40.0;
    iems_ev_trigger_decision_t d = step("A7-max<min", &cfg, &state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.active, state.active);
    assert_int_equal(d.next_state.trigger, state.trigger);
    assert_int_equal(d.next_state.trigger_since_ms, state.trigger_since_ms);

    cfg = cfg_default();
    cfg.ratio = NAN;
    d = step("A7-ratio-nan", &cfg, &state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.trigger_since_ms, state.trigger_since_ms);

    cfg = cfg_default();
    cfg.min_limit_kw = NAN;
    d = step("A7-min-nan", &cfg, &state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.trigger_since_ms, state.trigger_since_ms);

    cfg = cfg_default();
    cfg.max_limit_kw = INFINITY;
    d = step("A7-max-inf", &cfg, &state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);

    cfg = cfg_default();
    iems_ev_trigger_input_t bad_cp = input(NAN, 800.0, 1000.0, 3000);
    d = iems_ev_trigger_evaluate(&cfg, &state, &bad_cp);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.trigger_since_ms, 1000);

    iems_ev_trigger_input_t bad_grid = input(1.5, INFINITY, 1000.0, 3000);
    d = iems_ev_trigger_evaluate(&cfg, &state, &bad_grid);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);

    iems_ev_trigger_input_t bad_threshold = input(1.5, 800.0, -INFINITY, 3000);
    d = iems_ev_trigger_evaluate(&cfg, &state, &bad_threshold);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);

    d = iems_ev_trigger_evaluate(NULL, &state, &in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.trigger_since_ms, state.trigger_since_ms);

    d = iems_ev_trigger_evaluate(&cfg, &state, NULL);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_close(d.target_kw, 0.0);
    assert_int_equal(d.next_state.trigger_since_ms, state.trigger_since_ms);

    /* Rule 4: BAD_CONFIG is validated before NOT_INACTIVE. */
    iems_ev_trigger_state_t active_state = {true, false, 0};
    cfg = cfg_default();
    cfg.max_limit_kw = 40.0;
    d = step("A7-active-bad", &cfg, &active_state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_IDLE);
    assert_true(d.next_state.active);

    /* Rule 4: NOT_INACTIVE keeps reason IDLE and the state unchanged. */
    cfg = cfg_default();
    d = step("A7-active", &cfg, &active_state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_NOT_INACTIVE);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_IDLE);
    assert_true(d.next_state.active);
    assert_close(d.target_kw, 0.0);

    /* Rule 1: max == min is a valid flat limit; a negative min is not. */
    cfg = cfg_default();
    cfg.max_limit_kw = cfg.min_limit_kw;
    d = step("A7-max==min", &cfg, &state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    cfg.min_limit_kw = -1.0;
    cfg.max_limit_kw = EV_MAX;
    d = step("A7-min<0", &cfg, &state, in);
    assert_int_equal(d.status, IEMS_EV_TRIGGER_BAD_CONFIG);
    assert_int_equal(d.next_state.trigger, state.trigger);
}

static void test_clock_backwards(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {false, true, 1000};

    iems_ev_trigger_decision_t d = step("A8", &cfg, &state, input(1.5, 800.0, 1000.0, 500));
    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_WAITING);
    assert_false(d.active);
    assert_true(d.trigger);
    assert_close(d.target_kw, 0.0);
    assert_true(d.next_state.trigger);
    assert_int_equal(d.next_state.trigger_since_ms, 1000);
}

static void test_cp_drop(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t state = {false, true, 1000};

    iems_ev_trigger_decision_t d = step("A9", &cfg, &state, input(0.5, 800.0, 1000.0, 1500));
    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_IDLE);
    assert_false(d.active);
    assert_false(d.trigger);
    assert_false(d.next_state.trigger);
    assert_close(d.target_kw, EV_MIN);
    /* cp loss clears the flag only; the edge timestamp is untouched. */
    assert_int_equal(d.next_state.trigger_since_ms, 1000);

    /* Rule 8: cp < 1 clears the trigger even when the clock is behind. */
    d = step("A9-back", &cfg, &state, input(0.5, 800.0, 1000.0, 500));
    assert_int_equal(d.status, IEMS_EV_TRIGGER_OK);
    assert_int_equal(d.reason, IEMS_EV_TRIGGER_IDLE);
    assert_false(d.next_state.trigger);
    assert_close(d.target_kw, EV_MIN);
    assert_int_equal(d.next_state.trigger_since_ms, 1000);
}

static uint64_t rng_next(uint64_t *state) {
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 2685821657736338717ULL;
}

static void test_property_10k(void **unused) {
    (void)unused;
    iems_ev_trigger_cfg_t cfg = cfg_default();
    iems_ev_trigger_state_t st = {0};
    uint64_t rng = 0x9e3779b97f4a7c15ULL;
    uint64_t now = 0;
    int violations = 0;
    int transitions = 0;
    int idle_ticks = 0;
    int waiting_ticks = 0;
    int triggered_ticks = 0;
    int backwards_ticks = 0;
    int runs = 0;
    int scenario_left = 0;

    for (int i = 0; i < 10000; i++) {
        /* active never clears, so restart the scenario periodically to cover
         * IDLE -> WAITING -> TRIGGERED more than once. */
        bool new_run = scenario_left == 0;
        if (new_run) {
            st = (iems_ev_trigger_state_t){0};
            scenario_left = 20 + (int)(rng_next(&rng) % 31ULL);
            runs++;
        }
        scenario_left--;
        now += 1ULL + rng_next(&rng) % 5000ULL;
        if ((rng_next(&rng) & 15ULL) == 0ULL && now > 3000ULL) {
            now -= 1ULL + rng_next(&rng) % 3000ULL;
            backwards_ticks++;
        }
        double cp = new_run ? 0.2
                            : (rng_next(&rng) % 3ULL == 0ULL)
                                  ? (double)(rng_next(&rng) % 100ULL) / 100.0
                                  : 1.0 + (double)(rng_next(&rng) % 400ULL) / 100.0;
        double grid = (double)(rng_next(&rng) % 1601ULL);
        double threshold = 500.0 + (double)(rng_next(&rng) % 1001ULL);

        iems_ev_trigger_input_t in = input(cp, grid, threshold, now);
        iems_ev_trigger_state_t prev = st;
        iems_ev_trigger_decision_t d = iems_ev_trigger_evaluate(&cfg, &prev, &in);

        if (d.status == IEMS_EV_TRIGGER_OK) {
            if (d.target_kw < 0.0 || d.target_kw > EV_MAX) violations++;
            if (!new_run && prev.active && !d.next_state.active) violations++;
            if (!prev.active && d.next_state.active) {
                uint64_t since = prev.trigger ? prev.trigger_since_ms : now;
                if (d.reason != IEMS_EV_TRIGGER_TRIGGERED || cp < 1.0) violations++;
                if (now < since || now - since < EV_DELAY_MS) violations++;
            }
            if (d.next_state.trigger_since_ms != prev.trigger_since_ms &&
                !(!prev.trigger && d.next_state.trigger && d.next_state.trigger_since_ms == now)) {
                violations++;
            }
            /* Rule 8 holds while the vehicle is present; v3 checks cp first
             * (v3:663), so cp < 1 clears the trigger even on a backwards
             * clock. */
            if (cp >= 1.0 && prev.trigger && now < prev.trigger_since_ms) {
                if (d.next_state.active || !d.next_state.trigger ||
                    d.next_state.trigger_since_ms != prev.trigger_since_ms ||
                    d.reason != IEMS_EV_TRIGGER_WAITING || d.target_kw != 0.0) {
                    violations++;
                }
            }
            if (d.reason == IEMS_EV_TRIGGER_IDLE) {
                idle_ticks++;
                if (d.next_state.trigger || cp >= 1.0 || d.target_kw != EV_MIN) violations++;
            } else if (d.reason == IEMS_EV_TRIGGER_WAITING) {
                waiting_ticks++;
                if (!d.next_state.trigger || d.target_kw != 0.0) violations++;
            } else if (d.reason == IEMS_EV_TRIGGER_TRIGGERED) {
                triggered_ticks++;
                double expect = floor((threshold - grid) * 1.0);
                if (expect > EV_MAX) expect = EV_MAX;
                if (expect < 0.0) expect = 0.0;
                if (!d.next_state.active || d.next_state.trigger || d.target_kw != expect) {
                    violations++;
                }
            } else {
                violations++;
            }
        } else if (d.status == IEMS_EV_TRIGGER_NOT_INACTIVE) {
            if (d.target_kw != 0.0 || d.next_state.active != prev.active ||
                d.next_state.trigger != prev.trigger ||
                d.next_state.trigger_since_ms != prev.trigger_since_ms) {
                violations++;
            }
        } else {
            violations++;
        }

        if (d.next_state.active != prev.active) transitions++;
        st = d.next_state;
    }

    printf(
        "property: 10000 ticks, %d runs, %d transitions, idle=%d waiting=%d triggered=%d "
        "backwards=%d, %d violations\n",
        runs, transitions, idle_ticks, waiting_ticks, triggered_ticks, backwards_ticks, violations);
    assert_int_equal(violations, 0);
    assert_true(runs > 0);
    assert_true(transitions > 0);
    assert_true(idle_ticks > 0);
    assert_true(waiting_ticks > 0);
    assert_true(triggered_ticks > 0);
    assert_true(backwards_ticks > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_idle),
        cmocka_unit_test(test_vehicle_arrival),
        cmocka_unit_test(test_trigger_boundary),
        cmocka_unit_test(test_max_clamp),
        cmocka_unit_test(test_negative_adjust),
        cmocka_unit_test(test_ratio_clamp),
        cmocka_unit_test(test_bad_config),
        cmocka_unit_test(test_clock_backwards),
        cmocka_unit_test(test_cp_drop),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
