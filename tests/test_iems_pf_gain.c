/**
 * @file test_iems_pf_gain.c
 * @brief Behavior tests for the pure PF plant-gain module (P5-03c slice).
 *
 * Expected values are derived from the ticket five-column spec and iems_v3
 * strategy_pf_ctrl.c:33-36,224-250,551-580,948, not from a run of the
 * implementation:
 *
 *   dm = m - m_prev; |dm| >= 0.15 (strict < rejects; exactly 0.15 accepts)
 *   dq = q_pcc - q_pcc_prev; g_raw = -dq / dm; 0.50 <= g_raw <= 2.00
 *   G_new = 0.2 * g_raw + 0.8 * G_old
 *   G_eff = ever ? max(G, 0.5) : 2.0
 *   landing = (q_pcc + q_last_cmd - G_eff * q_cmd_model) * sigma
 *   settled = 3 consecutive |q_pcc - q_prev| < 0.50 after the first sample
 *
 * Hand-computed goldens:
 *   0.2*0.9 + 0.8*1.0 = 0.98          (A2)
 *   0.2*0.5 + 0.8*1.0 = 0.90          (A4 lower edge)
 *   0.2*2.0 + 0.8*1.0 = 1.20          (A4 upper edge)
 *   (10 + 5 - 0.98*6) * 1  = 9.12     (A7)
 *   (10 + 5 - 2.00*6) * 1  = 3.00     (A7 before first identification)
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "iems_pf_gain.h"

#define EPS 1e-12
/* cmocka assert_float_equal casts to float; these are double formulas. */
#define assert_double_near(actual, expected, eps) \
    assert_true(fabs((double)(actual) - (double)(expected)) <= (double)(eps))

static void assert_state_fields(const iems_pf_gain_state_t *st, double gain, bool ever,
                                uint32_t still_count, double prev_q, bool have_prev) {
    assert_double_near(st->plant_gain_id, gain, EPS);
    assert_int_equal(st->gain_ever_id, ever);
    assert_int_equal(st->still_count, still_count);
    assert_double_near(st->prev_q, prev_q, EPS);
    assert_int_equal(st->have_prev, have_prev);
}

static void assert_state_unchanged(const iems_pf_gain_state_t *st,
                                   const iems_pf_gain_state_t *before) {
    assert_true(st->plant_gain_id == before->plant_gain_id);
    assert_int_equal(st->gain_ever_id, before->gain_ever_id);
    assert_int_equal(st->still_count, before->still_count);
    assert_true(st->prev_q == before->prev_q);
    assert_int_equal(st->have_prev, before->have_prev);
}

/* A1: v3 initial gain 1.0 (:948); effective is MAX until identification. */
static void test_init(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    double eff = iems_pf_gain_effective(&st);
    printf("[A1] init -> {G=%.17g ever=%d still=%u prev=%.17g have_prev=%d} effective=%.17g"
           " | expect {1.0,0,0,0,0} effective 2.0 (v3 :948, :243-246)\n",
           st.plant_gain_id, st.gain_ever_id, st.still_count, st.prev_q, st.have_prev, eff);
    assert_state_fields(&st, 1.0, false, 0, 0.0, false);
    assert_double_near(eff, 2.0, EPS);
}

/* A2: first accepted identification, g_raw = 0.9, G = 0.98. */
static void test_first_identification(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    bool ok = iems_pf_gain_update(&st, 1.0, 0.0, -0.9, 0.0);
    double eff = iems_pf_gain_effective(&st);
    printf("[A2] update(m=1.0, m_prev=0.0, q=-0.9, q_prev=0.0): dm=1.0 dq=-0.9"
           " g_raw=-dq/dm=0.9 G=0.2*0.9+0.8*1.0=0.98 -> ok=%d G=%.17g effective=%.17g"
           " | expect true, 0.98, 0.98\n",
           ok, st.plant_gain_id, eff);
    assert_true(ok);
    assert_state_fields(&st, 0.98, true, 0, 0.0, false);
    assert_double_near(eff, 0.98, EPS);
}

/* A3: |dm| = 0.149 rejects, |dm| = 0.15 accepts (v3 strict <), dm = 0 rejects. */
static void test_dm_threshold(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    iems_pf_gain_state_t before = st;
    bool small = iems_pf_gain_update(&st, 0.149, 0.0, -0.149, 0.0);
    printf("[A3a] update(0.149, 0.0, -0.149, 0.0): |dm|=0.149 < 0.15 -> ok=%d"
           " | expect false, state unchanged\n",
           small);
    assert_false(small);
    assert_state_unchanged(&st, &before);

    bool edge = iems_pf_gain_update(&st, 0.15, 0.0, -0.15, 0.0);
    printf("[A3b] update(0.15, 0.0, -0.15, 0.0): |dm|=0.15 allowed, g_raw=1.0"
           " G=0.2*1.0+0.8*1.0=1.0 -> ok=%d G=%.17g | expect true, 1.0\n",
           edge, st.plant_gain_id);
    assert_true(edge);
    assert_state_fields(&st, 1.0, true, 0, 0.0, false);

    iems_pf_gain_state_t zero = iems_pf_gain_state_init();
    before = zero;
    bool dm0 = iems_pf_gain_update(&zero, 1.0, 1.0, -1.0, 0.0);
    printf("[A3c] update(1.0, 1.0, -1.0, 0.0): dm=0 -> ok=%d"
           " | expect false, state unchanged\n",
           dm0);
    assert_false(dm0);
    assert_state_unchanged(&zero, &before);
}

/* A4: 0.49 rejects, 0.50 accepts, 2.00 accepts, 2.01 rejects (strict bounds). */
static void test_gain_clamp(void **state) {
    (void)state;
    const struct {
        double dq;
        bool accepted;
        double gain;
    } cases[] = {
        {-0.49, false, 1.0}, /* g_raw = 0.49 */
        {-0.50, true, 0.90}, /* G = 0.2*0.5 + 0.8*1.0 */
        {-2.00, true, 1.20}, /* G = 0.2*2.0 + 0.8*1.0 */
        {-2.01, false, 1.0}, /* g_raw = 2.01 */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_pf_gain_state_t st = iems_pf_gain_state_init();
        iems_pf_gain_state_t before = st;
        bool ok = iems_pf_gain_update(&st, 1.0, 0.0, cases[i].dq, 0.0);
        printf("[A4] dm=1.0 dq=%.17g g_raw=%.17g: ok=%d G=%.17g"
               " | expect ok=%d G=%.17g\n",
               cases[i].dq, -cases[i].dq, ok, st.plant_gain_id, cases[i].accepted,
               cases[i].gain);
        assert_int_equal(ok, cases[i].accepted);
        if (cases[i].accepted) {
            assert_state_fields(&st, cases[i].gain, true, 0, 0.0, false);
        } else {
            assert_state_unchanged(&st, &before);
        }
    }
}

/* A4 (PF-fix-A rule 4): a zero-initialized state identifies exactly like
 * iems_pf_gain_state_init(); the first low-pass uses the v3 initial 1.0, not
 * the zero plant_gain_id. */
static void test_zero_init_equivalence(void **state) {
    (void)state;
    iems_pf_gain_state_t zero = {0};
    iems_pf_gain_state_t init = iems_pf_gain_state_init();
    bool zok = iems_pf_gain_update(&zero, 1.0, 0.0, -0.9, 0.0);
    bool iok = iems_pf_gain_update(&init, 1.0, 0.0, -0.9, 0.0);
    printf("[A4] zero-init update -> ok=%d G=%.17g ever=%d; init -> ok=%d G=%.17g ever=%d"
           " | expect both 0.98/true\n",
           zok, zero.plant_gain_id, zero.gain_ever_id, iok, init.plant_gain_id,
           init.gain_ever_id);
    assert_true(zok);
    assert_true(iok);
    assert_state_fields(&zero, 0.98, true, 0, 0.0, false);
    assert_state_fields(&init, 0.98, true, 0, 0.0, false);

    /* Set but never identified also low-passes against 1.0. */
    iems_pf_gain_state_t stale = {.plant_gain_id = 0.4};
    bool sok = iems_pf_gain_update(&stale, 1.0, 0.0, -0.9, 0.0);
    printf("[A4] stale G=0.4 never identified -> ok=%d G=%.17g | expect 0.98\n", sok,
           stale.plant_gain_id);
    assert_true(sok);
    assert_double_near(stale.plant_gain_id, 0.98, EPS);
}

/* A5: non-finite inputs and a NULL state reject without touching the state. */
static void test_bad_inputs(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    assert_true(iems_pf_gain_update(&st, 1.0, 0.0, -0.9, 0.0));
    iems_pf_gain_state_t before = st;
    bool ok;

    ok = iems_pf_gain_update(&st, NAN, 0.0, -0.9, 0.0);
    printf("[A5a] q_cmd_model=NaN (dm NaN): ok=%d | expect false, state unchanged\n", ok);
    assert_false(ok);
    assert_state_unchanged(&st, &before);

    ok = iems_pf_gain_update(&st, INFINITY, 0.0, -0.9, 0.0);
    printf("[A5b] q_cmd_model=Inf (dm Inf): ok=%d | expect false, state unchanged\n", ok);
    assert_false(ok);
    assert_state_unchanged(&st, &before);

    ok = iems_pf_gain_update(&st, 1.0, NAN, -0.9, 0.0);
    printf("[A5c] q_cmd_model_prev=NaN (dm NaN): ok=%d | expect false, state unchanged\n", ok);
    assert_false(ok);
    assert_state_unchanged(&st, &before);

    ok = iems_pf_gain_update(&st, 1.0, 0.0, NAN, 0.0);
    printf("[A5d] q_pcc=NaN (dq NaN): ok=%d | expect false, state unchanged\n", ok);
    assert_false(ok);
    assert_state_unchanged(&st, &before);

    ok = iems_pf_gain_update(&st, 1.0, 0.0, INFINITY, 0.0);
    printf("[A5e] q_pcc=Inf (dq Inf): ok=%d | expect false, state unchanged\n", ok);
    assert_false(ok);
    assert_state_unchanged(&st, &before);

    ok = iems_pf_gain_update(NULL, 1.0, 0.0, -0.9, 0.0);
    printf("[A5f] st=NULL: ok=%d | expect false\n", ok);
    assert_false(ok);
}

/* A6: effective gain and the v3 g_pred branch. */
static void test_effective(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    double eff = iems_pf_gain_effective(&st);
    printf("[A6a] ever=false G=%.17g -> effective=%.17g | expect 2.0\n", st.plant_gain_id, eff);
    assert_double_near(eff, 2.0, EPS);

    st.gain_ever_id = true;
    st.plant_gain_id = 0.4;
    eff = iems_pf_gain_effective(&st);
    printf("[A6b] ever=true G=0.4 -> effective=%.17g | expect 0.5 (clamped to MIN)\n", eff);
    assert_double_near(eff, 0.5, EPS);

    st.plant_gain_id = 0.5;
    eff = iems_pf_gain_effective(&st);
    printf("[A6c] ever=true G=0.5 -> effective=%.17g | expect 0.5 (boundary)\n", eff);
    assert_double_near(eff, 0.5, EPS);

    st.plant_gain_id = 1.5;
    eff = iems_pf_gain_effective(&st);
    printf("[A6d] ever=true G=1.5 -> effective=%.17g | expect 1.5\n", eff);
    assert_double_near(eff, 1.5, EPS);

    st.plant_gain_id = NAN;
    eff = iems_pf_gain_effective(&st);
    printf("[A6e] ever=true G=NaN -> effective=%.17g | expect 0.5 (defensive MIN)\n", eff);
    assert_double_near(eff, 0.5, EPS);

    st.plant_gain_id = INFINITY;
    eff = iems_pf_gain_effective(&st);
    printf("[A6f] ever=true G=Inf -> effective=%.17g | expect 0.5 (defensive MIN)\n", eff);
    assert_double_near(eff, 0.5, EPS);

    eff = iems_pf_gain_effective(NULL);
    printf("[A6g] st=NULL -> effective=%.17g | expect 2.0\n", eff);
    assert_double_near(eff, 2.0, EPS);
}

/* A7: landing prediction goldens and bad inputs. */
static void test_landing(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    st.gain_ever_id = true;
    st.plant_gain_id = 0.98;
    double landing = iems_pf_predict_landing(&st, 10.0, 5.0, 6.0, 1.0);
    printf("[A7a] G=0.98 (10 + 5 - 0.98*6) * 1 = 9.12 -> %.17g | expect 9.12\n", landing);
    assert_double_near(landing, 9.12, EPS);

    landing = iems_pf_predict_landing(&st, 10.0, 5.0, 6.0, -1.0);
    printf("[A7b] G=0.98 sigma=-1 -> %.17g | expect -9.12\n", landing);
    assert_double_near(landing, -9.12, EPS);

    iems_pf_gain_state_t fresh = iems_pf_gain_state_init();
    landing = iems_pf_predict_landing(&fresh, 10.0, 5.0, 6.0, 1.0);
    printf("[A7c] ever=false effective=2.0 (10 + 5 - 2.0*6) * 1 -> %.17g | expect 3.0\n",
           landing);
    assert_double_near(landing, 3.0, EPS);

    landing = iems_pf_predict_landing(NULL, 10.0, 5.0, 6.0, 1.0);
    printf("[A7d] st=NULL -> %.17g | expect 0.0\n", landing);
    assert_double_near(landing, 0.0, EPS);

    landing = iems_pf_predict_landing(&st, NAN, 5.0, 6.0, 1.0);
    printf("[A7e] q_pcc=NaN -> %.17g | expect 0.0\n", landing);
    assert_double_near(landing, 0.0, EPS);

    landing = iems_pf_predict_landing(&st, 10.0, INFINITY, 6.0, 1.0);
    printf("[A7f] q_last_cmd=Inf -> %.17g | expect 0.0\n", landing);
    assert_double_near(landing, 0.0, EPS);

    landing = iems_pf_predict_landing(&st, 10.0, 5.0, NAN, 1.0);
    printf("[A7g] q_cmd_model=NaN -> %.17g | expect 0.0\n", landing);
    assert_double_near(landing, 0.0, EPS);

    landing = iems_pf_predict_landing(&st, 10.0, 5.0, 6.0, NAN);
    printf("[A7h] sigma=NaN -> %.17g | expect 0.0\n", landing);
    assert_double_near(landing, 0.0, EPS);
}

/* A8: settle tracker; exactly 0.50 does not count (v3 strict <). */
static void test_settle(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    const struct {
        double q;
        uint32_t still_count;
        bool settled;
    } steps[] = {
        {0.0, 0, false}, /* first sample seeds prev_q, never counts */
        {0.4, 1, false},
        {0.9, 0, false}, /* 0.9 - 0.4 == 0.5 exactly: boundary, does not settle */
        {0.9, 1, false},
        {0.9, 2, false},
        {0.9, 3, true},
    };
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        double diff = st.have_prev ? fabs(steps[i].q - st.prev_q) : 0.0;
        iems_pf_settle_track(&st, steps[i].q);
        bool settled = iems_pf_settled(&st);
        printf("[A8] track(%.17g): |q-prev|=%.17g -> still=%u settled=%d"
               " | expect still=%u settled=%d\n",
               steps[i].q, diff, st.still_count, settled, steps[i].still_count,
               steps[i].settled);
        assert_int_equal(st.still_count, steps[i].still_count);
        assert_int_equal(settled, steps[i].settled);
        assert_double_near(st.prev_q, steps[i].q, EPS);
        assert_true(st.have_prev);
    }

    /* Ticket A8 ends with 1.4 after 0.9 as a "diff 0.5" reset. In IEEE double
     * 1.4 - 0.9 = 0.49999999999999989, one ulp below 0.50, so it is not the
     * boundary and the strict rule counts it (still_count 3 -> 4, stayed
     * settled). The exact 0.50 boundary is the 0.4 -> 0.9 step above. A jump
     * above 0.50 resets the count and clears settled. */
    iems_pf_settle_track(&st, 1.5);
    printf("[A8] track(1.5) after 0.9: |q-prev|=%.17g -> still=%u settled=%d"
           " | expect still=0 settled=0 (jump above 0.50 resets)\n",
           fabs(1.5 - 0.9), st.still_count, iems_pf_settled(&st));
    assert_int_equal(st.still_count, 0);
    assert_false(iems_pf_settled(&st));
}

/* A8: non-finite samples and NULL are no-ops. */
static void test_settle_bad_input(void **state) {
    (void)state;
    iems_pf_gain_state_t st = iems_pf_gain_state_init();
    iems_pf_settle_track(&st, 3.0);
    iems_pf_gain_state_t before = st;
    iems_pf_settle_track(&st, NAN);
    printf("[A8] track(NaN) -> {still=%u prev=%.17g have_prev=%d}"
           " | expect state unchanged\n",
           st.still_count, st.prev_q, st.have_prev);
    assert_state_unchanged(&st, &before);
    iems_pf_settle_track(&st, INFINITY);
    printf("[A8] track(Inf) -> {still=%u prev=%.17g have_prev=%d}"
           " | expect state unchanged\n",
           st.still_count, st.prev_q, st.have_prev);
    assert_state_unchanged(&st, &before);
    iems_pf_settle_track(NULL, 1.0);
}

/* A9: 10k deterministic ticks; gain range, gain_ever_id monotonicity, the
 * low-pass recurrence, reject leaves the state untouched, and settled equals
 * three consecutive finite deltas below 0.50. */
static uint32_t lcg_next(uint32_t *seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed;
}

static void test_property_10k(void **state) {
    (void)state;
    iems_pf_gain_state_t st = {0}; /* zero init must match init() (rule 4) */
    uint32_t seed = 20261127u;
    uint32_t accepted = 0;
    uint32_t rejected = 0;
    uint32_t settled_ticks = 0;
    int violations = 0;
    double gain_min = 2.0;
    double gain_max = 0.50;
    double cmd = 0.0;
    double pcc = 0.0;
    double last_q = 0.0;
    double ref_prev = 0.0;
    bool ref_have = false;
    uint32_t ref_count = 0;

    for (int i = 0; i < 10000; i++) {
        double dm_step = ((int32_t)(lcg_next(&seed) % 2001u) - 1000) / 1000.0; /* -1.000..1.000 */
        double dq_step = ((int32_t)(lcg_next(&seed) % 4001u) - 2000) / 500.0;  /* -4.000..4.000 */
        double cmd_prev = cmd;
        double pcc_prev = pcc;
        cmd += dm_step;
        pcc += dq_step;

        iems_pf_gain_state_t before = st;
        bool ok = iems_pf_gain_update(&st, cmd, cmd_prev, pcc, pcc_prev);
        if (ok) {
            accepted++;
            double dm = cmd - cmd_prev;
            double g_raw = -(pcc - pcc_prev) / dm;
            double g_prev = before.gain_ever_id ? before.plant_gain_id : IEMS_PF_GAIN_INIT;
            double expected = 0.2 * g_raw + 0.8 * g_prev;
            if (!isfinite(st.plant_gain_id) || fabs(st.plant_gain_id - expected) > EPS) {
                if (violations < 5) {
                    printf("[A9] counterexample tick %d: update recurrence G=%.17g"
                           " expected %.17g (dm=%.17g dq=%.17g)\n",
                           i, st.plant_gain_id, expected, dm, pcc - pcc_prev);
                }
                violations++;
            }
            if (st.still_count != before.still_count || st.prev_q != before.prev_q ||
                st.have_prev != before.have_prev) {
                if (violations < 5) printf("[A9] counterexample tick %d: update touched settle fields\n", i);
                violations++;
            }
        } else {
            rejected++;
            if (st.plant_gain_id != before.plant_gain_id ||
                st.gain_ever_id != before.gain_ever_id ||
                st.still_count != before.still_count || st.prev_q != before.prev_q ||
                st.have_prev != before.have_prev) {
                if (violations < 5) printf("[A9] counterexample tick %d: rejected update changed state\n", i);
                violations++;
            }
        }
        if (st.gain_ever_id &&
            (!isfinite(st.plant_gain_id) || st.plant_gain_id < 0.50 || st.plant_gain_id > 2.00)) {
            if (violations < 5) printf("[A9] counterexample tick %d: G=%.17g out of [0.5,2]\n", i, st.plant_gain_id);
            violations++;
        }
        if (before.gain_ever_id && !st.gain_ever_id) {
            if (violations < 5) printf("[A9] counterexample tick %d: gain_ever_id went true -> false\n", i);
            violations++;
        }
        if (st.gain_ever_id) {
            if (st.plant_gain_id < gain_min) gain_min = st.plant_gain_id;
            if (st.plant_gain_id > gain_max) gain_max = st.plant_gain_id;
        }

        double step = ((int32_t)(lcg_next(&seed) % 21u) - 10) / 10.0;
        if (i % 97 == 0) step = ((int32_t)(lcg_next(&seed) % 2001u) - 1000) / 100.0;
        last_q += step;
        iems_pf_settle_track(&st, last_q);
        if (!ref_have) {
            ref_have = true;
            ref_count = 0;
        } else if (fabs(last_q - ref_prev) < 0.5) { /* spec SETTLE_EPS */
            ref_count++;
        } else {
            ref_count = 0;
        }
        ref_prev = last_q;
        bool settled = iems_pf_settled(&st);
        if (st.still_count != ref_count || settled != (ref_count >= 3)) { /* spec SETTLE_N */
            if (violations < 5) {
                printf("[A9] counterexample tick %d: settled=%d still=%u, reference settled=%d still=%u\n",
                       i, settled, st.still_count, ref_count >= 3, ref_count);
            }
            violations++;
        }
        if (settled) settled_ticks++;
    }

    printf("[A9] property 10k: accepted=%u rejected=%u settled_ticks=%u"
           " G_range=[%.17g, %.17g] counterexamples=%d | expect 0 counterexamples,"
           " G within [0.5,2]\n",
           accepted, rejected, settled_ticks, gain_min, gain_max, violations);
    assert_int_equal(violations, 0);
    assert_true(accepted > 0);
    assert_true(rejected > 0);
    assert_true(settled_ticks > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_init),
        cmocka_unit_test(test_first_identification),
        cmocka_unit_test(test_zero_init_equivalence),
        cmocka_unit_test(test_dm_threshold),
        cmocka_unit_test(test_gain_clamp),
        cmocka_unit_test(test_bad_inputs),
        cmocka_unit_test(test_effective),
        cmocka_unit_test(test_landing),
        cmocka_unit_test(test_settle),
        cmocka_unit_test(test_settle_bad_input),
        cmocka_unit_test(test_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
