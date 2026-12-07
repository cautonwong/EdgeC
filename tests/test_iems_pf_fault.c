/**
 * @file test_iems_pf_fault.c
 * @brief Behavior tests for the pure PF FAULT ramp/recovery step (P5-03c).
 *
 * Expected values are derived from the ticket five-column spec
 * (/home/edge/migration/p5-03c-pf-fault-2026-11-28.md) and iems_v3
 * strategy_pf_ctrl.c:897-930,448-462, not from a run of the implementation:
 *
 *   ramp branch (|q| > 0.50): q_cmd = apply_factor(q, 0.5), i.e.
 *     q_new = q * 0.5, |q_new| < 0.50 -> 0; STAY, dispatch, no zeroing.
 *   zero branch (|q| <= 0.50): q_cmd 0, no dispatch, zero feedback, then
 *     !enabled -> DISABLED; meter_ok && pcs_ok -> RECOVERED; else STAY.
 *   NULL / non-finite q -> BAD_CONFIG with no dispatch and no zeroing.
 *
 * Hand-computed goldens:
 *   10 * 0.5 = 5.0; |5.0| >= 0.50 keeps                 (A1)
 *   0.8 * 0.5 = 0.4; |0.4| < 0.50 -> 0, still dispatch  (A2)
 *   0.5 is not > 0.50 -> zero branch; 0.5000001 * 0.5 =
 *     0.25000005 < 0.50 -> 0, dispatch                    (A3)
 *   10 with enabled=false still ramps 5.0, STAY            (A4)
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>

#include "iems_pf_fault.h"

#define EPS 1e-12
/* cmocka assert_float_equal casts to float; these are double formulas. */
#define assert_double_near(actual, expected, eps) \
    assert_true(fabs((double)(actual) - (double)(expected)) <= (double)(eps))

static void check_decision(const char *tag, double q, bool enabled, bool meter_ok, bool pcs_ok,
                           iems_pf_fault_status_t want_status, double want_q, bool want_dispatch,
                           bool want_zero) {
    iems_pf_fault_input_t in = {
        .q_cmd_model = q,
        .enabled = enabled,
        .meter_ok = meter_ok,
        .pcs_ok = pcs_ok,
    };
    iems_pf_fault_decision_t d = iems_pf_fault_step(&in);
    printf(
        "[%s] q=%.17g enabled=%d meter=%d pcs=%d ->"
        " {status=%d, q_cmd=%.17g, dispatch=%d, zero=%d}"
        " | expect {status=%d, q_cmd=%.17g, dispatch=%d, zero=%d}\n",
        tag, in.q_cmd_model, in.enabled, in.meter_ok, in.pcs_ok, d.status, d.q_cmd, d.dispatch,
        d.zero_feedback, want_status, want_q, want_dispatch, want_zero);
    assert_int_equal(d.status, want_status);
    assert_double_near(d.q_cmd, want_q, EPS);
    assert_int_equal(d.dispatch, want_dispatch);
    assert_int_equal(d.zero_feedback, want_zero);
}

/* A1: |q| far above the threshold is halved and dispatched, status STAY. */
static void test_a1_ramp_halves(void **state) {
    (void)state;
    check_decision("A1", 10.0, true, true, true, IEMS_PF_FAULT_STAY, 5.0, true, false);
    check_decision("A1", -10.0, true, true, true, IEMS_PF_FAULT_STAY, -5.0, true, false);
    check_decision("A1", 1.0, true, true, true, IEMS_PF_FAULT_STAY, 0.5, true, false);
    check_decision("A1", -1.0, true, true, true, IEMS_PF_FAULT_STAY, -0.5, true, false);
}

/* A2: a ramp result below 0.50 dispatches 0 but is still a ramp (no zeroing). */
static void test_a2_ramp_to_zero(void **state) {
    (void)state;
    check_decision("A2", 0.8, true, true, true, IEMS_PF_FAULT_STAY, 0.0, true, false);
    check_decision("A2", -0.8, true, true, true, IEMS_PF_FAULT_STAY, 0.0, true, false);
    check_decision("A2", 0.6, true, true, true, IEMS_PF_FAULT_STAY, 0.0, true, false);
    check_decision("A2", 1.2, true, true, true, IEMS_PF_FAULT_STAY, 0.6, true, false);
}

/* A3: +-0.50 takes the zero branch; the next representable step above ramps. */
static void test_a3_boundary(void **state) {
    (void)state;
    check_decision("A3", 0.5, true, true, true, IEMS_PF_FAULT_RECOVERED, 0.0, false, true);
    check_decision("A3", -0.5, true, true, true, IEMS_PF_FAULT_RECOVERED, 0.0, false, true);
    check_decision("A3", 0.4999999, true, true, true, IEMS_PF_FAULT_RECOVERED, 0.0, false, true);
    check_decision("A3", 0.5000001, true, true, true, IEMS_PF_FAULT_STAY, 0.0, true, false);
    check_decision("A3", -0.5000001, true, true, true, IEMS_PF_FAULT_STAY, 0.0, true, false);
}

/* A4: the ramp arm runs before the enabled check, so disabled still ramps. */
static void test_a4_ramp_before_enable(void **state) {
    (void)state;
    check_decision("A4", 10.0, false, false, false, IEMS_PF_FAULT_STAY, 5.0, true, false);
    check_decision("A4", -10.0, false, true, true, IEMS_PF_FAULT_STAY, -5.0, true, false);
    check_decision("A4", 0.8, false, true, true, IEMS_PF_FAULT_STAY, 0.0, true, false);
}

/* A5: recovery needs enabled and both meter and PCS available. */
static void test_a5_recovery(void **state) {
    (void)state;
    check_decision("A5", 0.0, true, true, true, IEMS_PF_FAULT_RECOVERED, 0.0, false, true);
    check_decision("A5", 0.0, true, true, false, IEMS_PF_FAULT_STAY, 0.0, false, true);
    check_decision("A5", 0.0, true, false, true, IEMS_PF_FAULT_STAY, 0.0, false, true);
    check_decision("A5", 0.0, true, false, false, IEMS_PF_FAULT_STAY, 0.0, false, true);
}

/* A6: disabled wins over recovery in the zero branch. */
static void test_a6_disabled(void **state) {
    (void)state;
    check_decision("A6", 0.0, false, true, true, IEMS_PF_FAULT_DISABLED, 0.0, false, true);
    check_decision("A6", 0.5, false, true, true, IEMS_PF_FAULT_DISABLED, 0.0, false, true);
    check_decision("A6", 0.3, false, false, false, IEMS_PF_FAULT_DISABLED, 0.0, false, true);
}

/* A7: NULL and non-finite commands are BAD_CONFIG with no dispatch or zeroing. */
static void test_a7_bad_config(void **state) {
    (void)state;

    iems_pf_fault_decision_t d = iems_pf_fault_step(NULL);
    printf(
        "[A7] in=NULL -> {status=%d, q_cmd=%.17g, dispatch=%d, zero=%d}"
        " | expect BAD_CONFIG, 0, 0, 0\n",
        d.status, d.q_cmd, d.dispatch, d.zero_feedback);
    assert_int_equal(d.status, IEMS_PF_FAULT_BAD_CONFIG);
    assert_double_near(d.q_cmd, 0.0, EPS);
    assert_false(d.dispatch);
    assert_false(d.zero_feedback);

    const struct {
        double q;
        const char *why;
    } cases[] = {
        {NAN, "NaN"},
        {INFINITY, "+Inf"},
        {-INFINITY, "-Inf"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_pf_fault_input_t in = {
            .q_cmd_model = cases[i].q,
            .enabled = true,
            .meter_ok = true,
            .pcs_ok = true,
        };
        d = iems_pf_fault_step(&in);
        printf(
            "[A7] q=%s enabled=1 meter=1 pcs=1 ->"
            " {status=%d, q_cmd=%.17g, dispatch=%d, zero=%d}"
            " | expect BAD_CONFIG, 0, 0, 0\n",
            cases[i].why, d.status, d.q_cmd, d.dispatch, d.zero_feedback);
        assert_int_equal(d.status, IEMS_PF_FAULT_BAD_CONFIG);
        assert_double_near(d.q_cmd, 0.0, EPS);
        assert_false(d.dispatch);
        assert_false(d.zero_feedback);
    }
}

static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

/* The LCG low bits repeat with a short period; draw from the high bits. */
static uint32_t lcg_range(uint32_t *seed, uint32_t n) {
    return (lcg_next(seed) >> 16) % n;
}

/* Reference model evaluated directly from the ticket rules, never from the
 * module: ramp arithmetic, enabled-before-recovery, BAD_CONFIG first. */
static iems_pf_fault_decision_t reference_step(const iems_pf_fault_input_t *in) {
    if (!in || !isfinite(in->q_cmd_model)) {
        return (iems_pf_fault_decision_t){IEMS_PF_FAULT_BAD_CONFIG, 0.0, false, false};
    }
    if (fabs(in->q_cmd_model) > 0.5) {
        double q_new = in->q_cmd_model * 0.5;
        if (fabs(q_new) < 0.5) q_new = 0.0;
        return (iems_pf_fault_decision_t){IEMS_PF_FAULT_STAY, q_new, true, false};
    }
    iems_pf_fault_status_t status = IEMS_PF_FAULT_STAY;
    if (!in->enabled) {
        status = IEMS_PF_FAULT_DISABLED;
    } else if (in->meter_ok && in->pcs_ok) {
        status = IEMS_PF_FAULT_RECOVERED;
    }
    return (iems_pf_fault_decision_t){status, 0.0, false, true};
}

/* A8: 10k deterministic inputs against the ticket reference model plus the
 * stated invariants: dispatch iff |q| > 0.50, ramp magnitude bound, state
 * exclusivity, DISABLED priority, and BAD_CONFIG never for finite input. */
static void test_a8_property_10k(void **state) {
    (void)state;
    static const double mags[] = {0.0,  0.1, 0.25,      0.4999999, 0.5,  0.5000001,
                                  0.75, 1.0, 1.0000001, 2.0,       10.0, 1e6};
    uint32_t seed = 20261128u;
    uint32_t ramp = 0, zero_disabled = 0, zero_recovered = 0, zero_stay = 0;
    int violations = 0;

    for (int i = 0; i < 10000; i++) {
        double q;
        if (lcg_range(&seed, 4) == 0) {
            q = ((double)lcg_range(&seed, 200001) - 100000.0) / 1000.0;
        } else {
            q = mags[lcg_range(&seed, sizeof(mags) / sizeof(mags[0]))];
            if (lcg_range(&seed, 2) != 0) q = -q;
        }
        iems_pf_fault_input_t in = {
            .q_cmd_model = q,
            .enabled = lcg_range(&seed, 2) != 0,
            .meter_ok = lcg_range(&seed, 2) != 0,
            .pcs_ok = lcg_range(&seed, 2) != 0,
        };
        iems_pf_fault_decision_t got = iems_pf_fault_step(&in);
        iems_pf_fault_decision_t ref = reference_step(&in);

        bool dispatch_matches = got.dispatch == (fabs(q) > 0.5);
        bool zero_matches = got.zero_feedback == (fabs(q) <= 0.5);
        bool q_matches = fabs(got.q_cmd - ref.q_cmd) <= EPS;
        bool magnitude_ok = !got.dispatch || fabs(got.q_cmd) <= 0.5 * fabs(q) + EPS;
        bool flat_zero_ok = got.dispatch || got.q_cmd == 0.0;
        bool status_ref_ok = got.status == ref.status;
        bool state_exclusive = got.status == IEMS_PF_FAULT_STAY ||
                               got.status == IEMS_PF_FAULT_DISABLED ||
                               got.status == IEMS_PF_FAULT_RECOVERED;
        bool disabled_priority =
            got.status != IEMS_PF_FAULT_DISABLED || (!in.enabled && !got.dispatch);
        bool recovered_ok = got.status != IEMS_PF_FAULT_RECOVERED ||
                            (in.enabled && in.meter_ok && in.pcs_ok && !got.dispatch);
        bool stay_zero_ok = !(got.status == IEMS_PF_FAULT_STAY && !got.dispatch) ||
                            !(in.enabled && in.meter_ok && in.pcs_ok);
        bool dispatch_state_ok = !got.dispatch || got.status == IEMS_PF_FAULT_STAY;

        if (!(dispatch_matches && zero_matches && q_matches && magnitude_ok && flat_zero_ok &&
              status_ref_ok && state_exclusive && disabled_priority && recovered_ok &&
              stay_zero_ok && dispatch_state_ok)) {
            if (violations < 5) {
                printf(
                    "[A8] counterexample tick %d: q=%.17g enabled=%d meter=%d pcs=%d"
                    " -> {status=%d, q_cmd=%.17g, dispatch=%d, zero=%d},"
                    " reference {status=%d, q_cmd=%.17g, dispatch=%d, zero=%d}\n",
                    i, q, in.enabled, in.meter_ok, in.pcs_ok, got.status, got.q_cmd, got.dispatch,
                    got.zero_feedback, ref.status, ref.q_cmd, ref.dispatch, ref.zero_feedback);
            }
            violations++;
        }

        if (got.dispatch) {
            ramp++;
        } else if (got.status == IEMS_PF_FAULT_DISABLED) {
            zero_disabled++;
        } else if (got.status == IEMS_PF_FAULT_RECOVERED) {
            zero_recovered++;
        } else {
            zero_stay++;
        }
    }

    printf(
        "[A8] property 10k: ramp=%u zero_disabled=%u zero_recovered=%u zero_stay=%u"
        " violations=%d | expect 0 violations, every class exercised\n",
        ramp, zero_disabled, zero_recovered, zero_stay, violations);
    assert_int_equal(violations, 0);
    assert_true(ramp > 0);
    assert_true(zero_disabled > 0);
    assert_true(zero_recovered > 0);
    assert_true(zero_stay > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_ramp_halves), cmocka_unit_test(test_a2_ramp_to_zero),
        cmocka_unit_test(test_a3_boundary),    cmocka_unit_test(test_a4_ramp_before_enable),
        cmocka_unit_test(test_a5_recovery),    cmocka_unit_test(test_a6_disabled),
        cmocka_unit_test(test_a7_bad_config),  cmocka_unit_test(test_a8_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
