/**
 * @file test_iems_pf_alloc.c
 * @brief Behavior tests for the pure PF reactive allocation module (P5-03c).
 *
 * Expected values are hand-derived from the ticket five-column spec and
 * iems_v3 strategy_pf_ctrl.c:294-448, not from a run of the implementation:
 *
 *   c = p_max > |p_cur| ? sqrt(p_max^2 - p_cur^2) : 0
 *   w_c = (weight <= 0 ? 1 : weight) * c
 *   weight_sum = sum of eligible w_c with w_c >= 0.01
 *   q_i = q_total * w_c / weight_sum (against weight_ok after a failure)
 *   pct = c > 0.1 ? q_i / c * 100 : 0
 *   quantize: clamp [-100,100], 0 < |pct| < 0.1 -> +/-0.1, round(pct*10)/10
 *
 * Hand-computed goldens:
 *   A1  w_c=10+10, q=10              -> q_i=5, pct 50, actual 5+5=10
 *   A2  w_c=10+20, q=15              -> q_i=5/10, pct 50/100, actual 15
 *   A3  w_c=10+10, q=30              -> pct 150 -> clamp 100, actual 20
 *   A6  w_c=10+10+10, q=30, #1 fails -> weight_ok=20, q_i=30*10/20=15
 *                                     -> pct 150 -> clamp 100, actual 10+10=20
 *   A6b same, q=10                   -> q_i=10*10/20=5, pct 50, actual 5+5=10
 *   A5  q=3.334, c=10                -> q_i=3.3340000000000005, pct=33.34 -> 33.3
 *       q=3.335, c=10                -> q_i=3.335, pct=33.35 (double
 *                                     33.3500000000000014) -> 33.4
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_pf_alloc.h"

#define EPS 1e-9
#define MAXU 64

static void dump_case(const char *tag, const iems_pf_alloc_unit_t *units, size_t count,
                      const iems_pf_alloc_out_t *out, const iems_pf_alloc_result_t *r) {
    printf("[%s] status=%d available=%.17g actual=%.17g max_abs=%.17g ok=%u failed=%u clipped=%d\n",
           tag, (int)r->status, r->available_q, r->actual_q, r->max_abs_pct,
           (unsigned)r->dispatch_ok, (unsigned)r->dispatch_failed, (int)r->clipped);
    for (size_t i = 0; i < count; i++) {
        printf("  [%s] unit[%zu] w=%.17g pmax=%.17g pcur=%.17g elig=%d failed=%d"
               " -> pct=%.17g actual=%.17g\n",
               tag, i, units[i].weight, units[i].p_max_kw, units[i].p_cur_kw,
               (int)units[i].eligible, (int)units[i].failed, out[i].pct, out[i].actual_q);
    }
}

static void assert_result(const iems_pf_alloc_result_t *r, iems_pf_alloc_status_t status,
                          double available_q, double actual_q, double max_abs_pct, int ok,
                          int failed, bool clipped) {
    assert_int_equal(r->status, status);
    assert_float_equal(r->available_q, available_q, EPS);
    assert_float_equal(r->actual_q, actual_q, EPS);
    assert_float_equal(r->max_abs_pct, max_abs_pct, EPS);
    assert_int_equal(r->dispatch_ok, ok);
    assert_int_equal(r->dispatch_failed, failed);
    assert_int_equal(r->clipped, clipped);
}

/* A1: equal weights split evenly; negative q mirrors the sign. */
static void test_equal_weights(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 2, 10.0, 0.0, out, &r);
    dump_case("A1", units, 2, out, &r);
    printf("[A1] expect pct 50/50, actual 5+5=10, max 50, ok 2, clipped 0\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 50.0, EPS);
    assert_float_equal(out[1].pct, 50.0, EPS);
    assert_float_equal(out[0].actual_q, 5.0, EPS);
    assert_float_equal(out[1].actual_q, 5.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);

    st = iems_pf_alloc_plan(units, 2, -10.0, 0.0, out, &r);
    dump_case("A1neg", units, 2, out, &r);
    printf("[A1neg] expect pct -50/-50, actual -5-5=-10, max 50, ok 2\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, -50.0, EPS);
    assert_float_equal(out[1].pct, -50.0, EPS);
    assert_float_equal(out[0].actual_q, -5.0, EPS);
    assert_float_equal(out[1].actual_q, -5.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, -10.0, -10.0, 50.0, 2, 0, false);
}

/* A2: cabinet scale weights w_c = 10 and 20 split q=15 into 5 and 10. */
static void test_weighted_share(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 2.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 2, 15.0, 0.0, out, &r);
    dump_case("A2", units, 2, out, &r);
    printf("[A2] w_c=10/20, weight_sum=30: q_i=5/10 -> pct 50/100, actual 5+10=15\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 50.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_float_equal(out[0].actual_q, 5.0, EPS);
    assert_float_equal(out[1].actual_q, 10.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 15.0, 15.0, 100.0, 2, 0, false);
}

/* A3: raw pct 150 clamps to 100; actual is capped at the two capacities. */
static void test_capacity_clamp(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 2, 30.0, 0.0, out, &r);
    dump_case("A3", units, 2, out, &r);
    printf("[A3] q_i=15, raw pct 150 -> clamp 100 each, actual 10+10=20, max 100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 100.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_float_equal(out[0].actual_q, 10.0, EPS);
    assert_float_equal(out[1].actual_q, 10.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 30.0, 20.0, 100.0, 2, 0, false);
}

/* A4: the 0.1 minimum step. q=0.01 already yields 0.1; q=0.001 is the case
 * the step actually changes (raw pct 0.01 would round to 0 without it). */
static void test_min_step(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[1] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[1];
    iems_pf_alloc_result_t r;
    const struct {
        const char *tag;
        double q;
        double pct;
        double actual;
    } cases[] = {
        {"A4", 0.01, 0.1, 0.01},
        {"A4min", 0.001, 0.1, 0.01},
        {"A4neg", -0.001, -0.1, -0.01},
        {"A4zero", 0.0, 0.0, 0.0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_pf_alloc_status_t st =
            iems_pf_alloc_plan(units, 1, cases[i].q, 0.0, out, &r);
        dump_case(cases[i].tag, units, 1, out, &r);
        printf("[%s] q=%.17g -> pct=%.17g actual=%.17g | expect %.17g/%.17g\n", cases[i].tag,
               cases[i].q, out[0].pct, out[0].actual_q, cases[i].pct, cases[i].actual);
        assert_int_equal(st, IEMS_PF_ALLOC_OK);
        assert_float_equal(out[0].pct, cases[i].pct, EPS);
        assert_float_equal(out[0].actual_q, cases[i].actual, EPS);
        assert_float_equal(r.max_abs_pct, fabs(cases[i].pct), EPS);
    }
}

/* A5: round to one decimal, C round (half away from zero). */
static void test_quantize(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[1] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[1];
    iems_pf_alloc_result_t r;
    const struct {
        const char *tag;
        double q;
        double pct;
        double actual;
    } cases[] = {
        {"A5down", 3.334, 33.3, 3.33},
        {"A5up", 3.335, 33.4, 3.34},
        {"A5half", 0.025, 0.3, 0.03}, /* pct*10 == 2.5 exactly: half away -> 0.3,
                                         half-even would give 0.2 */
        {"A5down_neg", -3.334, -33.3, -3.33},
        {"A5up_neg", -3.335, -33.4, -3.34},
        {"A5half_neg", -0.025, -0.3, -0.03},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_pf_alloc_status_t st =
            iems_pf_alloc_plan(units, 1, cases[i].q, 0.0, out, &r);
        dump_case(cases[i].tag, units, 1, out, &r);
        printf("[%s] q=%.17g -> pct=%.17g actual=%.17g | expect %.17g/%.17g\n", cases[i].tag,
               cases[i].q, out[0].pct, out[0].actual_q, cases[i].pct, cases[i].actual);
        assert_int_equal(st, IEMS_PF_ALLOC_OK);
        assert_float_equal(out[0].pct, cases[i].pct, EPS);
        assert_float_equal(out[0].actual_q, cases[i].actual, EPS);
    }
}

/* A6: redistribution. The ticket's equal-capacity q=30 case saturates at the
 * 100% clamp, so A6b uses q=10 where weight_ok and weight_sum disagree. */
static void test_redistribution(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[3] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[3];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 3, 30.0, 0.0, out, &r);
    dump_case("A6", units, 3, out, &r);
    printf("[A6] weight_sum=30, failed #1 -> weight_ok=20; q_i=300/20=15"
           " -> pct 150 -> clamp 100; actual 10+10=20, failed 1, ok 2\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 100.0, EPS);
    assert_float_equal(out[1].pct, 0.0, EPS);
    assert_float_equal(out[2].pct, 100.0, EPS);
    assert_float_equal(out[0].actual_q, 10.0, EPS);
    assert_float_equal(out[1].actual_q, 0.0, EPS);
    assert_float_equal(out[2].actual_q, 10.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 30.0, 20.0, 100.0, 2, 1, false);

    st = iems_pf_alloc_plan(units, 3, 10.0, 0.0, out, &r);
    dump_case("A6b", units, 3, out, &r);
    printf("[A6b] q=10, weight_ok=20: q_i=100/20=5 -> pct 50 each;"
           " weight_sum would give 33.3; actual 5+5=10\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 50.0, EPS);
    assert_float_equal(out[1].pct, 0.0, EPS);
    assert_float_equal(out[2].pct, 50.0, EPS);
    assert_float_equal(out[0].actual_q, 5.0, EPS);
    assert_float_equal(out[2].actual_q, 5.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 1, false);
}

/* A6c: an excluded unit is never counted as failed, so no redistribution. */
static void test_failed_only_counted_when_participating(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        /* failed flag set, but c=0: out of this round, not a dispatch failure */
        {.weight = 1.0, .p_max_kw = 0.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 2, 10.0, 0.0, out, &r);
    dump_case("A6c", units, 2, out, &r);
    printf("[A6c] unit0 w_c=0: excluded, failed not counted; unit1 gets pct 100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 100.0, 1, 0, false);

    /* The same rule for an ineligible failed unit. */
    const iems_pf_alloc_unit_t inelig[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = false, .failed = true},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(inelig, 2, 10.0, 0.0, out, &r);
    dump_case("A6c2", inelig, 2, out, &r);
    printf("[A6c2] unit0 ineligible: not counted as failed; unit1 gets pct 100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 100.0, 1, 0, false);
}

/* Capacity exists but every participating unit failed: NO_DISPATCH (not OK,
 * and not NO_CAPACITY, which stays reserved for weight_sum < 0.01). */
static void test_all_failed_is_no_dispatch(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = true},
    };
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 2, -10.0, 0.0, out, &r);
    dump_case("A6d", units, 2, out, &r);
    printf("[A6d] all failed: status NO_DISPATCH, pct 0/0, ok 0 failed 2, actual 0\n");
    assert_int_equal(st, IEMS_PF_ALLOC_NO_DISPATCH);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 0.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_NO_DISPATCH, -10.0, 0.0, 0.0, 0, 2, false);
}

/* A7: no capacity zeroes every output, including available_q and clipped. */
static void test_no_capacity(void **state) {
    (void)state;
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    const iems_pf_alloc_unit_t zero_cap[2] = {
        {.weight = 1.0, .p_max_kw = 0.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 5.0, .p_cur_kw = 6.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_status_t st = iems_pf_alloc_plan(zero_cap, 2, 100.0, 20.0, out, &r);
    dump_case("A7a", zero_cap, 2, out, &r);
    printf("[A7a] all c=0 (p_max=0; p_cur>p_max): NO_CAPACITY, all outputs 0,"
           " clipped 0 even though q=100 > q_avail=20\n");
    assert_int_equal(st, IEMS_PF_ALLOC_NO_CAPACITY);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 0.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_NO_CAPACITY, 0.0, 0.0, 0.0, 0, 0, false);

    const iems_pf_alloc_unit_t ineligible[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = false, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = false, .failed = true},
    };
    st = iems_pf_alloc_plan(ineligible, 2, 10.0, 0.0, out, &r);
    dump_case("A7b", ineligible, 2, out, &r);
    printf("[A7b] all ineligible: NO_CAPACITY, all outputs 0\n");
    assert_int_equal(st, IEMS_PF_ALLOC_NO_CAPACITY);
    assert_result(&r, IEMS_PF_ALLOC_NO_CAPACITY, 0.0, 0.0, 0.0, 0, 0, false);

    const iems_pf_alloc_unit_t tiny[2] = {
        {.weight = 1.0, .p_max_kw = 0.003, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 0.004, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(tiny, 2, 10.0, 0.0, out, &r);
    dump_case("A7c", tiny, 2, out, &r);
    printf("[A7c] w_c=0.003+0.004=0.007 < 0.01: NO_CAPACITY, all outputs 0\n");
    assert_int_equal(st, IEMS_PF_ALLOC_NO_CAPACITY);
    assert_result(&r, IEMS_PF_ALLOC_NO_CAPACITY, 0.0, 0.0, 0.0, 0, 0, false);
}

/* A8: q_avail clipping, its strict > 0.1 gate and the changed-value flag. */
static void test_q_avail_clip(void **state) {
    (void)state;
    const iems_pf_alloc_unit_t units[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    iems_pf_alloc_out_t out[2];
    iems_pf_alloc_result_t r;

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, 2, 100.0, 20.0, out, &r);
    dump_case("A8", units, 2, out, &r);
    printf("[A8] q=100 q_avail=20 -> available 20, clipped 1, q_i=10 -> pct 100,"
           " actual 20\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 100.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 20.0, 20.0, 100.0, 2, 0, true);

    st = iems_pf_alloc_plan(units, 2, 10.0, 20.0, out, &r);
    dump_case("A8in", units, 2, out, &r);
    printf("[A8in] q=10 within q_avail=20 -> available 10, clipped 0, pct 50/50\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 50.0, EPS);
    assert_float_equal(out[1].pct, 50.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);

    st = iems_pf_alloc_plan(units, 2, 100.0, 0.1, out, &r);
    dump_case("A8gate", units, 2, out, &r);
    printf("[A8gate] q_avail=0.1 is not > 0.1: no clip, available 100, pct 100/100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 100.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 100.0, 20.0, 100.0, 2, 0, false);

    st = iems_pf_alloc_plan(units, 2, 20.0, 20.0, out, &r);
    dump_case("A8eq", units, 2, out, &r);
    printf("[A8eq] q=20 == q_avail: value unchanged, clipped 0\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_result(&r, IEMS_PF_ALLOC_OK, 20.0, 20.0, 100.0, 2, 0, false);

    st = iems_pf_alloc_plan(units, 2, -100.0, 20.0, out, &r);
    dump_case("A8neg", units, 2, out, &r);
    printf("[A8neg] q=-100 q_avail=20 -> available -20, clipped 1, pct -100, actual -20\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, -100.0, EPS);
    assert_float_equal(out[1].pct, -100.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, -20.0, -20.0, 100.0, 2, 0, true);
}

/* Non-finite scalars and NULL/count violations are BAD_CONFIG with zeroed
 * outputs; a non-finite unit field only takes that unit out. */
static void test_bad_input(void **state) {
    (void)state;
    iems_pf_alloc_unit_t units[65];
    iems_pf_alloc_out_t out[65];
    iems_pf_alloc_result_t r;
    for (size_t i = 0; i < 65; i++) {
        units[i] = (iems_pf_alloc_unit_t){.weight = 1.0,
                                          .p_max_kw = 10.0,
                                          .p_cur_kw = 0.0,
                                          .eligible = true,
                                          .failed = false};
    }

    iems_pf_alloc_status_t st = iems_pf_alloc_plan(NULL, 2, 10.0, 0.0, out, &r);
    printf("[A8bad] units=NULL -> status=%d | expect BAD_CONFIG, result zeroed\n", (int)st);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_result(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    st = iems_pf_alloc_plan(units, 2, 10.0, 0.0, NULL, &r);
    printf("[A8bad] out=NULL -> status=%d | expect BAD_CONFIG, result zeroed\n", (int)st);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_result(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    st = iems_pf_alloc_plan(units, 2, 10.0, 0.0, out, NULL);
    printf("[A8bad] result=NULL -> status=%d | expect BAD_CONFIG, out untouched\n", (int)st);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);

    iems_pf_alloc_out_t untouched[2];
    iems_pf_alloc_out_t expected_untouched[2];
    memset(untouched, 0xAA, sizeof untouched);
    memcpy(expected_untouched, untouched, sizeof untouched);
    st = iems_pf_alloc_plan(units, 2, 10.0, 0.0, untouched, NULL);
    printf("[A8bad] result=NULL with sentinel out -> status=%d | expect BAD_CONFIG, bytes unchanged\n", (int)st);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_memory_equal(untouched, expected_untouched, sizeof untouched);

    st = iems_pf_alloc_plan(units, 0, 10.0, 0.0, out, &r);
    printf("[A8bad] count=0 -> status=%d | expect BAD_CONFIG, result zeroed\n", (int)st);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_result(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    memset(out, 0xAA, sizeof(out));
    st = iems_pf_alloc_plan(units, 65, 10.0, 0.0, out, &r);
    printf("[A8bad] count=65 > 64 -> status=%d out[0].pct=%.17g"
           " | expect BAD_CONFIG, zeroed\n",
           (int)st, out[0].pct);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    st = iems_pf_alloc_plan(units, 2, NAN, 0.0, out, &r);
    printf("[A8bad] q_total=NaN -> status=%d out[0].pct=%.17g | expect BAD_CONFIG, zeroed\n",
           (int)st, out[0].pct);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 0.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    st = iems_pf_alloc_plan(units, 2, 10.0, INFINITY, out, &r);
    printf("[A8bad] q_avail=Inf -> status=%d | expect BAD_CONFIG, zeroed\n", (int)st);
    assert_int_equal(st, IEMS_PF_ALLOC_BAD_CONFIG);
    assert_result(&r, IEMS_PF_ALLOC_BAD_CONFIG, 0.0, 0.0, 0.0, 0, 0, false);

    /* One broken unit does not fail the plan; the other still dispatches. */
    const iems_pf_alloc_unit_t broken_max[2] = {
        {.weight = 1.0, .p_max_kw = NAN, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(broken_max, 2, 10.0, 0.0, out, &r);
    dump_case("A8unit", broken_max, 2, out, &r);
    printf("[A8unit] unit0 p_max=NaN -> that unit c=0, plan OK, unit1 pct 100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 100.0, 1, 0, false);

    const iems_pf_alloc_unit_t broken_cur[2] = {
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = INFINITY, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(broken_cur, 2, 10.0, 0.0, out, &r);
    dump_case("A8unit2", broken_cur, 2, out, &r);
    printf("[A8unit2] unit0 p_cur=Inf -> that unit c=0, plan OK, unit1 pct 100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);

    const iems_pf_alloc_unit_t broken_w[2] = {
        {.weight = NAN, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = 1.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(broken_w, 2, 10.0, 0.0, out, &r);
    dump_case("A8unit3", broken_w, 2, out, &r);
    printf("[A8unit3] unit0 weight=NaN -> that unit c=0, plan OK, unit1 pct 100\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[1].pct, 100.0, EPS);

    /* weight <= 0 counts as 1. */
    const iems_pf_alloc_unit_t nonpos[2] = {
        {.weight = 0.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
        {.weight = -2.0, .p_max_kw = 10.0, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(nonpos, 2, 10.0, 0.0, out, &r);
    dump_case("A8w", nonpos, 2, out, &r);
    printf("[A8w] weight 0/-2 -> 1: pct 50/50\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 50.0, EPS);
    assert_float_equal(out[1].pct, 50.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 10.0, 10.0, 50.0, 2, 0, false);

    /* pct stays 0 when c <= 0.1 even though the unit participates. */
    const iems_pf_alloc_unit_t small_c[1] = {
        {.weight = 1.0, .p_max_kw = 0.1, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(small_c, 1, 1.0, 0.0, out, &r);
    dump_case("A8c", small_c, 1, out, &r);
    printf("[A8c] c=0.1 (not > 0.1): pct 0, actual 0, ok 1\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_float_equal(out[0].actual_q, 0.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 1.0, 0.0, 0.0, 1, 0, false);

    /* w_c == 0.01 participates (the rule excludes only < 0.01). */
    const iems_pf_alloc_unit_t edge_wc[1] = {
        {.weight = 1.0, .p_max_kw = 0.01, .p_cur_kw = 0.0, .eligible = true, .failed = false},
    };
    st = iems_pf_alloc_plan(edge_wc, 1, 1.0, 0.0, out, &r);
    dump_case("A8wc", edge_wc, 1, out, &r);
    printf("[A8wc] w_c=0.01 participates: status OK, pct 0 (c<=0.1), ok 1\n");
    assert_int_equal(st, IEMS_PF_ALLOC_OK);
    assert_float_equal(out[0].pct, 0.0, EPS);
    assert_result(&r, IEMS_PF_ALLOC_OK, 1.0, 0.0, 0.0, 1, 0, false);
}

/* A9: 10k deterministic plans against an independent spec reference, plus the
 * output invariants and determinism. */
static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

static double spec_capacity(const iems_pf_alloc_unit_t *u) {
    if (!isfinite(u->weight) || !isfinite(u->p_max_kw) || !isfinite(u->p_cur_kw)) return 0.0;
    double p_cur = fabs(u->p_cur_kw);
    if (!(u->p_max_kw > p_cur)) return 0.0;
    double c = sqrt(u->p_max_kw * u->p_max_kw - p_cur * p_cur);
    return isfinite(c) ? c : 0.0;
}

static double spec_wc(const iems_pf_alloc_unit_t *u) {
    double c = spec_capacity(u);
    double w = u->weight > 0.0 ? u->weight : 1.0;
    double wc = w * c;
    return isfinite(wc) ? wc : 0.0;
}

static double spec_quantize(double pct) {
    if (pct > 100.0) pct = 100.0;
    if (pct < -100.0) pct = -100.0;
    if (pct != 0.0 && fabs(pct) < 0.1) pct = pct > 0.0 ? 0.1 : -0.1;
    return round(pct * 10.0) / 10.0;
}

static void test_property_10k(void **state) {
    (void)state;
    uint32_t seed = 20261127u;
    int violations = 0;
    int no_capacity_cases = 0;
    int ok_cases = 0;
    int redistributed_cases = 0;
    int clipped_cases = 0;
    int failed_unit_cases = 0;
    int no_dispatch_cases = 0;

    for (int tick = 0; tick < 10000; tick++) {
        iems_pf_alloc_unit_t units[8];
        iems_pf_alloc_out_t out[8];
        iems_pf_alloc_out_t out2[8];
        iems_pf_alloc_result_t r;
        iems_pf_alloc_result_t r2;
        size_t count = 1 + lcg_next(&seed) % 8u;
        double q_total = ((int32_t)(lcg_next(&seed) % 40001u) - 20000) / 100.0;
        double q_avail;
        if (lcg_next(&seed) % 4u == 0) {
            q_avail = (lcg_next(&seed) % 101u) / 1000.0; /* 0..0.100 -> strict gate */
        } else {
            q_avail = 0.2 + (lcg_next(&seed) % 25000u) / 100.0;
        }

        for (size_t i = 0; i < count; i++) {
            double p_max = (lcg_next(&seed) % 10001u) / 200.0;    /* 0..50 */
            double frac = (lcg_next(&seed) % 1501u) / 1000.0;     /* 0..1.5 */
            units[i].weight = 0.5 + (lcg_next(&seed) % 2501u) / 1000.0; /* 0.5..3 */
            units[i].p_max_kw = p_max;
            units[i].p_cur_kw = p_max * frac;
            units[i].eligible = lcg_next(&seed) % 10u != 0;
            units[i].failed = units[i].eligible && lcg_next(&seed) % 5u == 0;
        }

        iems_pf_alloc_status_t st = iems_pf_alloc_plan(units, count, q_total, q_avail, out, &r);
        iems_pf_alloc_status_t st2 =
            iems_pf_alloc_plan(units, count, q_total, q_avail, out2, &r2);
        if (st != st2 || memcmp(out, out2, count * sizeof(out[0])) != 0 ||
            r.status != r2.status || r.available_q != r2.available_q ||
            r.actual_q != r2.actual_q || r.max_abs_pct != r2.max_abs_pct ||
            r.dispatch_ok != r2.dispatch_ok || r.dispatch_failed != r2.dispatch_failed ||
            r.clipped != r2.clipped) {
            if (violations < 5) printf("[A9] counterexample tick %d: not deterministic\n", tick);
            violations++;
        }

        /* Independent spec reference. */
        double wc[8];
        bool active[8];
        double weight_sum = 0.0;
        for (size_t i = 0; i < count; i++) {
            wc[i] = spec_wc(&units[i]);
            active[i] = units[i].eligible && wc[i] >= 0.01;
            if (active[i]) weight_sum += wc[i];
        }
        double q_used = q_total;
        bool clipped = false;
        if (q_avail > 0.1) {
            double lo = -q_avail;
            double hi = q_avail;
            double qc = q_total < lo ? lo : (q_total > hi ? hi : q_total);
            clipped = qc != q_total;
            q_used = qc;
        }
        if (clipped) clipped_cases++;

        bool expect_no_capacity = weight_sum < 0.01;
        uint8_t expect_dispatch_ok = 0;
        for (size_t i = 0; i < count; i++) {
            if (active[i] && !units[i].failed) expect_dispatch_ok++;
        }
        iems_pf_alloc_status_t expect_status =
            expect_no_capacity ? IEMS_PF_ALLOC_NO_CAPACITY
                               : (expect_dispatch_ok == 0 ? IEMS_PF_ALLOC_NO_DISPATCH
                                                          : IEMS_PF_ALLOC_OK);
        if (st != expect_status) {
            if (violations < 5) {
                printf("[A9] counterexample tick %d: status=%d expected=%d (weight_sum=%.17g)\n",
                       tick, (int)st, (int)expect_status, weight_sum);
            }
            violations++;
        }

        if (expect_no_capacity) {
            no_capacity_cases++;
            for (size_t i = 0; i < count; i++) {
                if (out[i].pct != 0.0 || out[i].actual_q != 0.0) {
                    if (violations < 5) {
                        printf("[A9] counterexample tick %d: NO_CAPACITY unit %zu not zero"
                               " (pct=%.17g actual=%.17g)\n",
                               tick, i, out[i].pct, out[i].actual_q);
                    }
                    violations++;
                }
            }
            if (r.available_q != 0.0 || r.actual_q != 0.0 || r.max_abs_pct != 0.0 ||
                r.dispatch_ok != 0 || r.dispatch_failed != 0 || r.clipped) {
                if (violations < 5) printf("[A9] counterexample tick %d: NO_CAPACITY result not zero\n", tick);
                violations++;
            }
        } else {
            ok_cases++;
            uint8_t ok = 0;
            uint8_t failed = 0;
            double weight_ok = 0.0;
            for (size_t i = 0; i < count; i++) {
                if (!active[i]) continue;
                if (units[i].failed) {
                    failed++;
                } else {
                    ok++;
                    weight_ok += wc[i];
                }
            }
            bool redistributed = failed > 0 && ok > 0 && weight_ok > 0.01;
            if (redistributed) redistributed_cases++;
            if (failed > 0) failed_unit_cases++;
            if (ok == 0) no_dispatch_cases++;
            double denom = redistributed ? weight_ok : weight_sum;
            double actual_sum = 0.0;
            double max_abs = 0.0;
            for (size_t i = 0; i < count; i++) {
                double pct = 0.0;
                double actual = 0.0;
                double c = spec_capacity(&units[i]);
                if (active[i] && !units[i].failed) {
                    double q_i = q_used * wc[i] / denom;
                    pct = c > 0.1 ? spec_quantize(q_i / c * 100.0) : 0.0;
                    actual = pct / 100.0 * c;
                    actual_sum += actual;
                    if (fabs(pct) > max_abs) max_abs = fabs(pct);
                }
                if (fabs(out[i].pct - pct) > EPS || fabs(out[i].actual_q - actual) > EPS) {
                    if (violations < 5) {
                        printf("[A9] counterexample tick %d unit %zu: pct=%.17g expected %.17g,"
                               " actual=%.17g expected %.17g (redist=%d)\n",
                               tick, i, out[i].pct, pct, out[i].actual_q, actual, redistributed);
                    }
                    violations++;
                }
                /* Invariants that must hold for every unit. */
                double p = out[i].pct;
                if (fabs(p) > 100.0 + EPS) {
                    if (violations < 5) printf("[A9] counterexample tick %d unit %zu: |pct|=%.17g > 100\n", tick, i, fabs(p));
                    violations++;
                }
                if (p != 0.0 && fabs(p) < 0.1 - EPS) {
                    if (violations < 5) printf("[A9] counterexample tick %d unit %zu: pct=%.17g in (0,0.1)\n", tick, i, p);
                    violations++;
                }
                if (fabs(p * 10.0 - round(p * 10.0)) > 1e-6) {
                    if (violations < 5) printf("[A9] counterexample tick %d unit %zu: pct=%.17g not one decimal\n", tick, i, p);
                    violations++;
                }
                if (units[i].failed && p != 0.0) {
                    if (violations < 5) printf("[A9] counterexample tick %d unit %zu: failed pct=%.17g\n", tick, i, p);
                    violations++;
                }
            }
            if (fabs(r.actual_q - actual_sum) > EPS || fabs(r.max_abs_pct - max_abs) > EPS ||
                r.dispatch_ok != ok || r.dispatch_failed != failed ||
                fabs(r.available_q - q_used) > EPS || r.clipped != clipped) {
                if (violations < 5) {
                    printf("[A9] counterexample tick %d: result actual=%.17g expected %.17g"
                           " max=%.17g expected %.17g ok=%u/%u failed=%u/%u"
                           " available=%.17g expected %.17g clipped=%d/%d\n",
                           tick, r.actual_q, actual_sum, r.max_abs_pct, max_abs,
                           (unsigned)r.dispatch_ok, (unsigned)ok,
                           (unsigned)r.dispatch_failed, (unsigned)failed, r.available_q, q_used,
                           (int)r.clipped, (int)clipped);
                }
                violations++;
            }
        }
    }

    printf("[A9] property 10k: ok=%d no_capacity=%d redistributed=%d clipped=%d"
           " failed_units=%d no_dispatch=%d counterexamples=%d"
           " | expect 0 counterexamples and all counters > 0\n",
           ok_cases, no_capacity_cases, redistributed_cases, clipped_cases, failed_unit_cases,
           no_dispatch_cases, violations);
    assert_int_equal(violations, 0);
    assert_true(no_capacity_cases > 0);
    assert_true(ok_cases > 0);
    assert_true(redistributed_cases > 0);
    assert_true(clipped_cases > 0);
    assert_true(failed_unit_cases > 0);
    assert_true(no_dispatch_cases > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_equal_weights),
        cmocka_unit_test(test_weighted_share),
        cmocka_unit_test(test_capacity_clamp),
        cmocka_unit_test(test_min_step),
        cmocka_unit_test(test_quantize),
        cmocka_unit_test(test_redistribution),
        cmocka_unit_test(test_failed_only_counted_when_participating),
        cmocka_unit_test(test_all_failed_is_no_dispatch),
        cmocka_unit_test(test_no_capacity),
        cmocka_unit_test(test_q_avail_clip),
        cmocka_unit_test(test_bad_input),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
