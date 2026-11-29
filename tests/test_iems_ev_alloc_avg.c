/**
 * @file test_iems_ev_alloc_avg.c
 * @brief P5-03c behavior tests for the pure weighted-average EV allocation.
 *
 * Expected values come from the ticket five-column spec and v3
 * evhub_management.c:346-490, never from a run of the implementation:
 *   A1: two online piles, total_need 40 -> avg_demand 20, avg_rated 30,
 *       all_time 40. w0 = 1 + 2*10/20 + 0.8*20/30 + 1.5*10/40 + 2.5*10/20
 *       = 4.158333; w1 = 1 + 2*30/20 + 0.8*40/30 + 1.5*30/40 + 2.5*30/40
 *       = 8.066667; total 12.225. assigned0 = min(34.01, 10) = 10,
 *       assigned1 = min(65.99, 30) = 30, remaining 60.
 *   A1b: same with pile1 need 80, total_need 90 -> avg_demand 45. w0
 *       = 3.602778, w1 = 9.247222, total 12.85; assigned1 = min(71.962819, 80)
 *       = 71.962819 and remaining 18.037181. A decrementing power_remain would
 *       give 64.76 and 25.24, so this case pins the v3 fact.
 *   A1c: extreme legal doubles. One pile need=rated=1e308, limit 100 ->
 *       weight 7.8, assigned 100, remaining 0. Two piles need=rated=8e307,
 *       limit 1e308 -> weight 7.05 each, share 5e307 each, sum 1e308. The
 *       demand term and the share divide before multiplying; multiply-first
 *       overflows and must go red. Non-finite outputs fail closed as
 *       BAD_CONFIG.
 *   A1d: total_need/count underflows to 0 for subnormal needs, so the
 *       avg_demand > 0 guard skips the demand term. This is a double
 *       representation limit, documented in the header, not a defect.
 *   A2: real_power 0 weights and assigns 0 even with need > 0.
 *   A3: two online piles with real_power 0 -> total_weight 0 -> no_weight,
 *       assigned 0, remaining = limit - offline.
 *   A4: rated 0 -> util 0, no division by zero; all_time 0 -> start 1.
 *   A5: a valid offline pile adds to all_time but not to charging_count or
 *       total_weight, exactly as v3:380-384.
 *   A6: every BAD_CONFIG trigger zeroes outputs and never writes piles;
 *       count 31 is legal, 32 is not; count 0 is legal; a negative
 *       charge_time_a_s or charge_time_b_s is BAD_CONFIG (rule 7 corrected
 *       2026-11-28).
 *   A7: 10k generated groups against an independent spec model (selection
 *       sort, separate expression grouping); 0 counterexamples required.
 */

#include <cmocka.h>
#include <inttypes.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_ev_alloc_avg.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000

static iems_ev_avg_pile_t pile_make(bool valid, bool offline, double need, double rated, double min,
                                    double real, int64_t time_a, int64_t time_b) {
    iems_ev_avg_pile_t pile = {0};
    pile.valid = valid;
    pile.offline = offline;
    pile.need_kw = need;
    pile.rated_kw = rated;
    pile.min_kw = min;
    pile.real_power_kw = real;
    pile.charge_time_a_s = time_a;
    pile.charge_time_b_s = time_b;
    return pile;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

/* Property comparisons use a relative tolerance: generated demand/need ratios
 * reach ~1e12, where a different summation order moves the last bits by more
 * than an absolute 1e-9. */
static bool close_rel(double actual, double expected) {
    return isfinite(actual) && fabs(actual - expected) <= EPS * fmax(1.0, fabs(expected));
}

/* Spec-derived factor breakdown for the human reading the log; the asserted
 * literals above are still the hand-derived values. */
static void print_factors(const char *tag, size_t index, const iems_ev_avg_pile_t *pile,
                          double avg_demand, double avg_rated, double all_time) {
    const double self = (double)pile->charge_time_a_s + (double)pile->charge_time_b_s;
    const double start = all_time > 0.0 ? self / all_time : 1.0;
    const double util = pile->rated_kw > 0.0 ? fmin(1.0, pile->need_kw / pile->rated_kw) : 0.0;
    const double demand = avg_demand > 0.0 ? 2.0 * (pile->need_kw / avg_demand) : 0.0;
    const double capacity = avg_rated > 0.0 ? 0.8 * pile->rated_kw / avg_rated : 0.0;
    printf("  %s[%zu] demand=%.4f capacity=%.4f start=%.4f(%.4f) util=%.4f(%.4f) weight=%.4f\n",
           tag, index, demand, capacity, start, 1.5 * start, util, 2.5 * util,
           1.0 + demand + capacity + 1.5 * start + 2.5 * util);
}

static iems_ev_avg_status_t run_avg(const char *tag, const iems_ev_avg_pile_t *piles, size_t count,
                                    double limit, double offline, double *weight, double *assigned,
                                    double *remaining, bool *no_weight) {
    iems_ev_alloc_avg_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.offline_total_kw = offline;
    io.weight = weight;
    io.assigned_kw = assigned;
    io.remaining_kw = remaining;
    io.no_weight = no_weight;

    printf("%s count=%zu limit=%.6g offline=%.6g\n", tag, count, limit, offline);
    for (size_t i = 0; i < count; i++) {
        printf("  pile[%zu] valid=%d offline=%d need=%.6g rated=%.6g min=%.6g real=%.6g tA=%" PRId64
               " tB=%" PRId64 "\n",
               i, (int)piles[i].valid, (int)piles[i].offline, piles[i].need_kw, piles[i].rated_kw,
               piles[i].min_kw, piles[i].real_power_kw, piles[i].charge_time_a_s,
               piles[i].charge_time_b_s);
    }
    const iems_ev_avg_status_t status = iems_ev_alloc_avg(&io);
    printf("  status=%d no_weight=%d remaining=%.6g\n", (int)status,
           no_weight != NULL ? (int)*no_weight : -1, remaining != NULL ? *remaining : 0.0);
    for (size_t i = 0; i < count; i++) {
        printf("  weight[%zu]=%.6g assigned[%zu]=%.6g\n", i, weight[i], i, assigned[i]);
    }
    return status;
}

static void test_a1_weight_and_first_pass(void **state) {
    (void)state;
    const iems_ev_avg_pile_t piles[2] = {
        pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 30.0, 40.0, 2.0, 5.0, 30, 0),
    };
    double weight[2] = {-1.0, -1.0};
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf("A1 factors: charging_count=2 avg_demand=20 avg_rated=30 all_time=40\n");
    print_factors("A1", 0, &piles[0], 20.0, 30.0, 40.0);
    print_factors("A1", 1, &piles[1], 20.0, 30.0, 40.0);
    assert_int_equal(run_avg("A1", piles, 2, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 4.158333333333333, "A1 w0");
    assert_close_msg(weight[1], 8.066666666666666, "A1 w1");
    assert_close_msg(assigned[0], 10.0, "A1 assigned0");
    assert_close_msg(assigned[1], 30.0, "A1 assigned1");
    assert_close_msg(remaining, 60.0, "A1 remaining");
    assert_false(no_weight);
}

static void test_a1b_power_remain_does_not_decrement(void **state) {
    (void)state;
    const iems_ev_avg_pile_t piles[2] = {
        pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 80.0, 40.0, 2.0, 5.0, 30, 0),
    };
    double weight[2] = {-1.0, -1.0};
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf("A1b factors: charging_count=2 avg_demand=45 avg_rated=30 all_time=40\n");
    print_factors("A1b", 0, &piles[0], 45.0, 30.0, 40.0);
    print_factors("A1b", 1, &piles[1], 45.0, 30.0, 40.0);
    assert_int_equal(run_avg("A1b", piles, 2, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 3.602777777777778, "A1b w0");
    assert_close_msg(weight[1], 9.247222222222222, "A1b w1");
    assert_close_msg(assigned[0], 10.0, "A1b assigned0");
    assert_close_msg(assigned[1], 71.96281884997838, "A1b assigned1 (fixed power_remain)");
    assert_close_msg(remaining, 18.03718115002162, "A1b remaining");
    assert_false(no_weight);
}

static void test_a1c_extreme_legal_doubles(void **state) {
    (void)state;
    const iems_ev_avg_pile_t single[1] = {
        pile_make(true, false, 1e308, 1e308, 0.0, 1.0, 1, 0),
    };
    double weight[1] = {-1.0};
    double assigned[1] = {-1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf("A1c single: 1 + 2*(1e308/1e308) + 0.8 + 1.5 + 2.5 = 7.8\n");
    assert_int_equal(
        run_avg("A1c", single, 1, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
        IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 7.8, "A1c single weight");
    assert_close_msg(assigned[0], 100.0, "A1c single assigned");
    assert_close_msg(remaining, 0.0, "A1c single remaining");
    assert_false(no_weight);

    const iems_ev_avg_pile_t pair[2] = {
        pile_make(true, false, 8e307, 8e307, 0.0, 1.0, 1, 0),
        pile_make(true, false, 8e307, 8e307, 0.0, 1.0, 1, 0),
    };
    double pair_weight[2] = {-1.0, -1.0};
    double pair_assigned[2] = {-1.0, -1.0};

    printf("A1c pair: weight 7.05 each, share 1e308 * (7.05/14.1) = 5e307 each\n");
    assert_int_equal(
        run_avg("A1c", pair, 2, 1e308, 0.0, pair_weight, pair_assigned, &remaining, &no_weight),
        IEMS_EV_AVG_OK);
    assert_close_msg(pair_weight[0], 7.05, "A1c pair w0");
    assert_close_msg(pair_weight[1], 7.05, "A1c pair w1");
    assert_close_msg(pair_assigned[0], 5e307, "A1c pair assigned0");
    assert_close_msg(pair_assigned[1], 5e307, "A1c pair assigned1");
    assert_close_msg(remaining, 0.0, "A1c pair remaining");
    assert_false(no_weight);
}

static void test_a1d_subnormal_avg_demand(void **state) {
    (void)state;
    const double min_subnormal = nextafter(0.0, 1.0);
    const iems_ev_avg_pile_t piles[3] = {
        pile_make(true, false, min_subnormal, 0.0, 0.0, 1.0, 0, 0),
        pile_make(true, false, 0.0, 0.0, 0.0, 1.0, 0, 0),
        pile_make(true, false, 0.0, 0.0, 0.0, 1.0, 0, 0),
    };
    double weight[3] = {-1.0, -1.0, -1.0};
    double assigned[3] = {-1.0, -1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf("A1d: total_need=min_subnormal, /3 underflows to 0, demand term skipped\n");
    assert_int_equal(run_avg("A1d", piles, 3, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 2.5, "A1d w0");
    assert_close_msg(weight[1], 2.5, "A1d w1");
    assert_close_msg(weight[2], 2.5, "A1d w2");
    assert_close_msg(assigned[0], min_subnormal, "A1d assigned0");
    assert_close_msg(assigned[1], 0.0, "A1d assigned1");
    assert_close_msg(assigned[2], 0.0, "A1d assigned2");
    assert_close_msg(remaining, 100.0, "A1d remaining");
    assert_false(no_weight);
}

static void test_a2_idle_pile(void **state) {
    (void)state;
    const iems_ev_avg_pile_t piles[2] = {
        pile_make(true, false, 10.0, 20.0, 0.0, 0.0, 10, 0),
        pile_make(true, false, 10.0, 20.0, 0.0, 5.0, 10, 0),
    };
    double weight[2] = {-1.0, -1.0};
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf("A2 factors: charging_count=2 avg_demand=10 avg_rated=20 all_time=20\n");
    print_factors("A2", 0, &piles[0], 10.0, 20.0, 20.0);
    print_factors("A2", 1, &piles[1], 10.0, 20.0, 20.0);
    assert_int_equal(run_avg("A2", piles, 2, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 0.0, "A2 idle weight");
    assert_close_msg(weight[1], 5.8, "A2 online weight");
    assert_close_msg(assigned[0], 0.0, "A2 idle assigned");
    assert_close_msg(assigned[1], 10.0, "A2 online assigned");
    assert_close_msg(remaining, 90.0, "A2 remaining");
    assert_false(no_weight);
}

static void test_a3_no_weight(void **state) {
    (void)state;
    const iems_ev_avg_pile_t piles[2] = {
        pile_make(true, false, 10.0, 20.0, 0.0, 0.0, 10, 0),
        pile_make(true, false, 10.0, 20.0, 0.0, 0.0, 10, 0),
    };
    double weight[2] = {-1.0, -1.0};
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = false;

    assert_int_equal(run_avg("A3", piles, 2, 100.0, 25.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 0.0, "A3 w0");
    assert_close_msg(weight[1], 0.0, "A3 w1");
    assert_close_msg(assigned[0], 0.0, "A3 assigned0");
    assert_close_msg(assigned[1], 0.0, "A3 assigned1");
    assert_close_msg(remaining, 75.0, "A3 remaining = limit - offline");
    assert_true(no_weight);
}

static void test_a4_zero_rated(void **state) {
    (void)state;
    const iems_ev_avg_pile_t piles[1] = {
        pile_make(true, false, 10.0, 0.0, 0.0, 5.0, 0, 0),
    };
    double weight[1] = {-1.0};
    double assigned[1] = {-1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf("A4 factors: rated 0 -> util 0; all_time 0 -> start 1\n");
    print_factors("A4", 0, &piles[0], 10.0, 0.0, 0.0);
    assert_int_equal(run_avg("A4", piles, 1, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 4.5, "A4 weight");
    assert_close_msg(assigned[0], 10.0, "A4 assigned");
    assert_close_msg(remaining, 90.0, "A4 remaining");
    assert_false(no_weight);
}

static void test_a5_offline_pile_in_all_time(void **state) {
    (void)state;
    const iems_ev_avg_pile_t piles[3] = {
        pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 30.0, 40.0, 2.0, 5.0, 30, 0),
        pile_make(true, true, 0.0, 0.0, 0.0, 0.0, 100, 0),
    };
    double weight[3] = {-1.0, -1.0, -1.0};
    double assigned[3] = {-1.0, -1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = true;

    printf(
        "A5 factors: charging_count=2 avg_demand=20 avg_rated=30 all_time=140 (offline 100 in)\n");
    print_factors("A5", 0, &piles[0], 20.0, 30.0, 140.0);
    print_factors("A5", 1, &piles[1], 20.0, 30.0, 140.0);
    assert_int_equal(run_avg("A5", piles, 3, 100.0, 0.0, weight, assigned, &remaining, &no_weight),
                     IEMS_EV_AVG_OK);
    assert_close_msg(weight[0], 3.8904761904761904, "A5 w0");
    assert_close_msg(weight[1], 7.2630952380952385, "A5 w1");
    assert_close_msg(weight[2], 0.0, "A5 offline weight");
    assert_close_msg(assigned[0], 10.0, "A5 assigned0");
    assert_close_msg(assigned[1], 30.0, "A5 assigned1");
    assert_close_msg(assigned[2], 0.0, "A5 offline assigned");
    assert_close_msg(remaining, 60.0, "A5 remaining");
    assert_false(no_weight);
}

typedef enum {
    BAD_LIMIT_NAN,
    BAD_LIMIT_NEG,
    BAD_OFFLINE_NAN,
    BAD_OFFLINE_NEG,
    BAD_NEED_NAN,
    BAD_NEED_NEG,
    BAD_RATED_NAN,
    BAD_RATED_NEG,
    BAD_MIN_NAN,
    BAD_MIN_NEG,
    BAD_REAL_NAN,
    BAD_REAL_NEG,
    BAD_TIME_A_NEG,
    BAD_TIME_B_NEG,
    BAD_KIND_COUNT
} bad_kind_t;

static const char *bad_kind_name(bad_kind_t kind) {
    static const char *const names[BAD_KIND_COUNT] = {
        "limit NaN",       "limit negative",  "offline_total NaN", "offline_total negative",
        "need NaN",        "need negative",   "rated NaN",         "rated negative",
        "min NaN",         "min negative",    "real_power NaN",    "real_power negative",
        "time_a negative", "time_b negative",
    };
    return names[kind];
}

static void apply_bad(bad_kind_t kind, iems_ev_alloc_avg_io_t *io, iems_ev_avg_pile_t *piles) {
    switch (kind) {
        case BAD_LIMIT_NAN:
            io->limit_kw = NAN;
            break;
        case BAD_LIMIT_NEG:
            io->limit_kw = -1.0;
            break;
        case BAD_OFFLINE_NAN:
            io->offline_total_kw = NAN;
            break;
        case BAD_OFFLINE_NEG:
            io->offline_total_kw = -1.0;
            break;
        case BAD_NEED_NAN:
            piles[1].need_kw = NAN;
            break;
        case BAD_NEED_NEG:
            piles[1].need_kw = -1.0;
            break;
        case BAD_RATED_NAN:
            piles[1].rated_kw = NAN;
            break;
        case BAD_RATED_NEG:
            piles[1].rated_kw = -1.0;
            break;
        case BAD_MIN_NAN:
            piles[1].min_kw = NAN;
            break;
        case BAD_MIN_NEG:
            piles[1].min_kw = -1.0;
            break;
        case BAD_REAL_NAN:
            piles[1].real_power_kw = NAN;
            break;
        case BAD_REAL_NEG:
            piles[1].real_power_kw = -1.0;
            break;
        case BAD_TIME_A_NEG:
            piles[1].charge_time_a_s = -1;
            break;
        case BAD_TIME_B_NEG:
            piles[1].charge_time_b_s = -1;
            break;
        case BAD_KIND_COUNT:
            break;
    }
}

static void test_a6_bad_config(void **state) {
    (void)state;
    const iems_ev_avg_pile_t base[2] = {
        pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 30.0, 40.0, 2.0, 5.0, 30, 0),
    };

    printf("A6 NULL io\n");
    assert_int_equal(iems_ev_alloc_avg(NULL), IEMS_EV_AVG_BAD_CONFIG);

    for (int kind = 0; kind < BAD_KIND_COUNT; kind++) {
        iems_ev_avg_pile_t piles[2];
        memcpy(piles, base, sizeof(piles));
        double weight[2] = {-1.0, -1.0};
        double assigned[2] = {-1.0, -1.0};
        double remaining = -1.0;
        bool no_weight = true;
        iems_ev_alloc_avg_io_t io = {0};
        io.piles = piles;
        io.count = 2;
        io.limit_kw = 100.0;
        io.weight = weight;
        io.assigned_kw = assigned;
        io.remaining_kw = &remaining;
        io.no_weight = &no_weight;
        apply_bad((bad_kind_t)kind, &io, piles);
        iems_ev_avg_pile_t before[2];
        memcpy(before, piles, sizeof(before));

        printf("A6 %s\n", bad_kind_name((bad_kind_t)kind));
        assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_BAD_CONFIG);
        assert_close_msg(weight[0], 0.0, "A6 weight0 zeroed");
        assert_close_msg(weight[1], 0.0, "A6 weight1 zeroed");
        assert_close_msg(assigned[0], 0.0, "A6 assigned0 zeroed");
        assert_close_msg(assigned[1], 0.0, "A6 assigned1 zeroed");
        assert_close_msg(remaining, 0.0, "A6 remaining zeroed");
        assert_false(no_weight);
        assert_memory_equal(piles, before, sizeof(before));
    }

    double weight[2] = {-1.0, -1.0};
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    bool no_weight = true;
    iems_ev_alloc_avg_io_t io = {0};
    io.count = 2;
    io.limit_kw = 100.0;
    io.weight = weight;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.no_weight = &no_weight;

    printf("A6 NULL piles\n");
    io.piles = NULL;
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_BAD_CONFIG);
    assert_close_msg(weight[0], 0.0, "A6 NULL piles weight0");
    assert_close_msg(weight[1], 0.0, "A6 NULL piles weight1");
    assert_close_msg(assigned[0], 0.0, "A6 NULL piles assigned0");
    assert_close_msg(assigned[1], 0.0, "A6 NULL piles assigned1");
    assert_close_msg(remaining, 0.0, "A6 NULL piles remaining");
    assert_false(no_weight);

    printf("A6 NULL weight\n");
    io.piles = base;
    io.weight = NULL;
    weight[0] = weight[1] = -1.0;
    assigned[0] = assigned[1] = -1.0;
    remaining = -1.0;
    no_weight = true;
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A6 NULL weight assigned0");
    assert_close_msg(assigned[1], 0.0, "A6 NULL weight assigned1");
    assert_close_msg(remaining, 0.0, "A6 NULL weight remaining");
    assert_false(no_weight);

    printf("A6 NULL assigned_kw\n");
    io.weight = weight;
    io.assigned_kw = NULL;
    weight[0] = weight[1] = -1.0;
    remaining = -1.0;
    no_weight = true;
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_BAD_CONFIG);
    assert_close_msg(weight[0], 0.0, "A6 NULL assigned weight0");
    assert_close_msg(weight[1], 0.0, "A6 NULL assigned weight1");
    assert_close_msg(remaining, 0.0, "A6 NULL assigned remaining");
    assert_false(no_weight);

    printf("A6 count 32 over the 31-pile cap\n");
    iems_ev_avg_pile_t piles32[32];
    double weight32[32];
    double assigned32[32];
    for (size_t i = 0; i < 32; i++) {
        piles32[i] = pile_make(true, false, 1.0, 10.0, 0.0, 1.0, (int64_t)i, 0);
        weight32[i] = -1.0;
        assigned32[i] = -1.0;
    }
    io.piles = piles32;
    io.count = 32;
    io.weight = weight32;
    io.assigned_kw = assigned32;
    remaining = -1.0;
    no_weight = true;
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_BAD_CONFIG);
    for (size_t i = 0; i < IEMS_EV_AVG_MAX_PILES; i++) {
        assert_close_msg(weight32[i], 0.0, "A6 count32 weight zeroed");
        assert_close_msg(assigned32[i], 0.0, "A6 count32 assigned zeroed");
    }
    assert_close_msg(weight32[IEMS_EV_AVG_MAX_PILES], -1.0, "A6 count32 no write past cap");
    assert_close_msg(assigned32[IEMS_EV_AVG_MAX_PILES], -1.0, "A6 count32 no write past cap");
    assert_close_msg(remaining, 0.0, "A6 count32 remaining");
    assert_false(no_weight);
}

static void test_a6_legal_edges(void **state) {
    (void)state;
    const iems_ev_avg_pile_t base[2] = {
        pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 30.0, 40.0, 2.0, 5.0, 30, 0),
    };
    iems_ev_avg_pile_t piles30[30];
    double weight30[30];
    double assigned30[30];
    for (size_t i = 0; i < 30; i++) {
        piles30[i] = pile_make(true, false, 1.0, 10.0, 0.0, 1.0, (int64_t)i, 0);
        weight30[i] = -1.0;
        assigned30[i] = -1.0;
    }
    double remaining = -1.0;
    bool no_weight = true;
    iems_ev_alloc_avg_io_t io = {0};
    io.piles = piles30;
    io.count = 30;
    io.limit_kw = 100.0;
    io.weight = weight30;
    io.assigned_kw = assigned30;
    io.remaining_kw = &remaining;
    io.no_weight = &no_weight;

    printf("A6 count=30 is legal\n");
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_OK);
    for (size_t i = 0; i < 30; i++) {
        assert_true(weight30[i] > 0.0);
        assert_true(assigned30[i] >= 0.0);
        assert_true(assigned30[i] <= 1.0);
    }
    assert_false(no_weight);

    iems_ev_avg_pile_t piles31[31];
    double weight31[31];
    double assigned31[31];
    for (size_t i = 0; i < 31; i++) {
        piles31[i] = pile_make(true, false, 1.0, 10.0, 0.0, 1.0, 10, 0);
        weight31[i] = -1.0;
        assigned31[i] = -1.0;
    }
    io.piles = piles31;
    io.count = 31;
    io.limit_kw = 100.0;
    io.weight = weight31;
    io.assigned_kw = assigned31;
    remaining = -1.0;
    no_weight = true;

    printf("A6 MAX=%d count=31 is legal\n", IEMS_EV_AVG_MAX_PILES);
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_OK);
    /* Identical piles: all_time 310, start 1/31, util 0.1,
     * weight = 1 + 2 + 0.8 + 1.5/31 + 0.25; share 100/31 > need so each 1. */
    const double expected_weight = 4.05 + 1.5 / 31.0;
    for (size_t i = 0; i < 31; i++) {
        assert_close_msg(weight31[i], expected_weight, "A6 count31 weight");
        assert_close_msg(assigned31[i], 1.0, "A6 count31 assigned");
    }
    assert_close_msg(remaining, 69.0, "A6 count31 remaining");
    assert_false(no_weight);

    printf("A6 count=0 is OK; remaining follows max(limit - offline, 0)\n");
    double slot_weight = -7.0;
    double slot_assigned = -7.0;
    io.piles = base;
    io.count = 0;
    io.limit_kw = 50.0;
    io.offline_total_kw = 20.0;
    io.weight = &slot_weight;
    io.assigned_kw = &slot_assigned;
    remaining = -1.0;
    no_weight = false;
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_OK);
    assert_close_msg(remaining, 30.0, "A6 count0 remaining");
    assert_true(no_weight);
    assert_close_msg(slot_weight, -7.0, "A6 count0 leaves weight");
    assert_close_msg(slot_assigned, -7.0, "A6 count0 leaves assigned");

    printf("A6 remaining_kw and no_weight may be NULL\n");
    io.piles = base;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.weight = weight30;
    io.assigned_kw = assigned30;
    io.remaining_kw = NULL;
    io.no_weight = NULL;
    assert_int_equal(iems_ev_alloc_avg(&io), IEMS_EV_AVG_OK);
    assert_close_msg(assigned30[0], 10.0, "A6 NULL optional assigned0");
    assert_close_msg(assigned30[1], 30.0, "A6 NULL optional assigned1");
}

/* ---------------------------------------------------------------- A7 */
/* Independent spec model: recomputes every factor from ticket rule 2 with its
 * own expression grouping and a selection-sort traversal, so an arithmetic bug
 * in either model surfaces as a mismatch. The implementation iterates input
 * order and keys every output by the original index; order is not observable. */

static uint64_t rng_state = 0x243F6A8885A308D3ULL;

static uint64_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ULL;
}

static double pick(const double *values, size_t count) {
    return values[rng_next() % count];
}

static double random_kw(void) {
    return (double)(rng_next() % 2000001ULL) / 1000.0;
}

static void generate_case(unsigned iter, iems_ev_avg_pile_t piles[IEMS_EV_AVG_MAX_PILES],
                          size_t *count, double *limit, double *offline) {
    static const double kNeed[] = {0.0,  1e-9, 0.001, 0.5,  1.0,  2.0,   5.0,
                                   10.0, 20.0, 30.0,  50.0, 80.0, 100.0, 1000.0};
    static const double kRated[] = {0.0,  1e-9, 0.001, 0.5,   1.0,   2.0,   5.0,
                                    10.0, 20.0, 40.0,  100.0, 300.0, 1000.0};
    static const double kLimit[] = {0.0, 1e-9, 0.5, 6.0, 10.0, 50.0, 100.0, 1000.0};
    static const int64_t kTimes[] = {0, 1, 5, 10, 20, 30, 60, 100, 3600};
    const size_t need_count = sizeof(kNeed) / sizeof(kNeed[0]);
    const size_t rated_count = sizeof(kRated) / sizeof(kRated[0]);
    const size_t limit_count = sizeof(kLimit) / sizeof(kLimit[0]);
    const size_t time_count = sizeof(kTimes) / sizeof(kTimes[0]);

    size_t n;
    if (iter % 1000u == 0u) {
        n = IEMS_EV_AVG_MAX_PILES;
    } else if (iter % 997u == 0u) {
        n = 1;
    } else if (iter % 991u == 0u) {
        n = 0;
    } else {
        n = (size_t)(rng_next() % (IEMS_EV_AVG_MAX_PILES + 1u));
    }
    *count = n;
    for (size_t i = 0; i < n; i++) {
        const bool valid = (rng_next() & 1u) != 0u;
        const bool is_offline = (rng_next() % 4u) == 0u;
        const double need = (rng_next() % 3u) == 0u ? random_kw() : pick(kNeed, need_count);
        const double rated = (rng_next() % 3u) == 0u ? random_kw() : pick(kRated, rated_count);
        const double min = (rng_next() % 3u) == 0u ? random_kw() : pick(kRated, rated_count);
        const double real = (rng_next() % 3u) == 0u ? random_kw() : pick(kNeed, need_count);
        const int64_t time_b = kTimes[rng_next() % time_count];
        const int64_t time_a = (rng_next() % 2u) == 0u ? time_b : kTimes[rng_next() % time_count];
        piles[i] = pile_make(valid, is_offline, need, rated, min, real, time_a, time_b);
    }
    *limit = (rng_next() % 3u) == 0u ? random_kw() : pick(kLimit, limit_count);
    *offline = (rng_next() % 3u) == 0u ? random_kw() : pick(kLimit, limit_count);
}

static void reference_avg(const iems_ev_avg_pile_t *piles, size_t count, double limit,
                          double offline, double ref_weight[IEMS_EV_AVG_MAX_PILES],
                          double ref_assigned[IEMS_EV_AVG_MAX_PILES], double *ref_remaining,
                          bool *ref_no_weight) {
    size_t online = 0;
    double rated_sum = 0.0;
    double all_time = 0.0;
    double total_need = 0.0;
    for (size_t i = 0; i < count; i++) {
        const iems_ev_avg_pile_t *pile = &piles[i];
        if (pile->valid) {
            all_time += (double)pile->charge_time_a_s + (double)pile->charge_time_b_s;
        }
        if (pile->valid && !pile->offline) {
            online++;
            rated_sum += pile->rated_kw;
            total_need += pile->need_kw;
        }
    }
    const double avg_demand = online > 0 ? total_need / (double)online : 0.0;
    const double avg_rated = online > 0 ? rated_sum / (double)online : 0.0;

    double total_weight = 0.0;
    for (size_t i = 0; i < count; i++) {
        const iems_ev_avg_pile_t *pile = &piles[i];
        double weight = 0.0;
        if (pile->valid && !pile->offline && pile->real_power_kw != 0.0) {
            const double self = (double)pile->charge_time_a_s + (double)pile->charge_time_b_s;
            const double start = all_time > 0.0 ? self / all_time : 1.0;
            const double util =
                pile->rated_kw > 0.0 ? fmin(1.0, pile->need_kw / pile->rated_kw) : 0.0;
            weight = 1.0 + 1.5 * start + 2.5 * util;
            if (avg_demand > 0.0) weight += 2.0 * (pile->need_kw / avg_demand);
            if (avg_rated > 0.0) weight += 0.8 * pile->rated_kw / avg_rated;
        }
        ref_weight[i] = weight;
        if (pile->valid && !pile->offline) total_weight += weight;
    }

    size_t order[IEMS_EV_AVG_MAX_PILES];
    for (size_t i = 0; i < count; i++) order[i] = i;
    for (size_t i = 0; i < count; i++) {
        size_t best = i;
        for (size_t j = i + 1; j < count; j++) {
            const size_t left = order[j];
            const size_t right = order[best];
            if (ref_weight[left] > ref_weight[right] ||
                (ref_weight[left] == ref_weight[right] && left < right)) {
                best = j;
            }
        }
        const size_t swap = order[i];
        order[i] = order[best];
        order[best] = swap;
    }

    double power_remain = limit - offline;
    if (power_remain < 0.0) power_remain = 0.0;
    for (size_t i = 0; i < count; i++) ref_assigned[i] = 0.0;
    if (total_weight > 0.0) {
        for (size_t k = 0; k < count; k++) {
            const size_t i = order[k];
            const iems_ev_avg_pile_t *pile = &piles[i];
            if (!pile->valid || pile->offline || !(pile->need_kw > 0.0)) continue;
            const double share = power_remain * (ref_weight[i] / total_weight);
            ref_assigned[i] = share < pile->need_kw ? share : pile->need_kw;
        }
    }
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) sum += ref_assigned[i];
    *ref_remaining = power_remain - sum;
    if (*ref_remaining < 0.0) *ref_remaining = 0.0;
    *ref_no_weight = !(total_weight > 0.0);
}

static int property_case(unsigned iter) {
    iems_ev_avg_pile_t piles[IEMS_EV_AVG_MAX_PILES];
    double weight[IEMS_EV_AVG_MAX_PILES];
    double assigned[IEMS_EV_AVG_MAX_PILES];
    double weight_again[IEMS_EV_AVG_MAX_PILES];
    double assigned_again[IEMS_EV_AVG_MAX_PILES];
    double ref_weight[IEMS_EV_AVG_MAX_PILES];
    double ref_assigned[IEMS_EV_AVG_MAX_PILES];
    size_t count = 0;
    double limit = 0.0;
    double offline = 0.0;
    int violations = 0;

    generate_case(iter, piles, &count, &limit, &offline);
    for (size_t i = 0; i < IEMS_EV_AVG_MAX_PILES; i++) {
        weight[i] = -12345.0;
        assigned[i] = -12345.0;
        weight_again[i] = -12345.0;
        assigned_again[i] = -12345.0;
    }

    iems_ev_alloc_avg_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.offline_total_kw = offline;
    io.weight = weight;
    io.assigned_kw = assigned;
    double remaining = -1.0;
    bool no_weight = true;
    io.remaining_kw = &remaining;
    io.no_weight = &no_weight;
    const iems_ev_avg_status_t status = iems_ev_alloc_avg(&io);

    io.weight = weight_again;
    io.assigned_kw = assigned_again;
    double remaining_again = -1.0;
    bool no_weight_again = true;
    io.remaining_kw = &remaining_again;
    io.no_weight = &no_weight_again;
    const iems_ev_avg_status_t status_again = iems_ev_alloc_avg(&io);

    double ref_remaining = -1.0;
    bool ref_no_weight = true;
    reference_avg(piles, count, limit, offline, ref_weight, ref_assigned, &ref_remaining,
                  &ref_no_weight);

    double power_remain = limit - offline;
    if (power_remain < 0.0) power_remain = 0.0;
    double sum = 0.0;
    double online_weight = 0.0;
    for (size_t i = 0; i < count; i++) {
        sum += assigned[i];
        if (piles[i].valid && !piles[i].offline) online_weight += weight[i];
    }

    if (status != IEMS_EV_AVG_OK || status_again != IEMS_EV_AVG_OK) {
        violations++;
        printf("property iter=%u status=%d/%d\n", iter, (int)status, (int)status_again);
    }
    if (memcmp(weight, weight_again, count * sizeof(weight[0])) != 0 ||
        memcmp(assigned, assigned_again, count * sizeof(assigned[0])) != 0 ||
        remaining != remaining_again || no_weight != no_weight_again) {
        violations++;
        printf("property iter=%u not deterministic\n", iter);
    }
    if (!close_rel(remaining, ref_remaining)) {
        violations++;
        printf("property iter=%u remaining=%.12f reference=%.12f\n", iter, remaining,
               ref_remaining);
    }
    if (no_weight != ref_no_weight) {
        violations++;
        printf("property iter=%u no_weight=%d reference=%d\n", iter, (int)no_weight,
               (int)ref_no_weight);
    }
    if (!isfinite(sum) ||
        fabs(sum + remaining - power_remain) > 1e-9 * (1.0 + fabs(power_remain))) {
        violations++;
        printf("property iter=%u sum=%.12f remaining=%.12f power_remain=%.12f\n", iter, sum,
               remaining, power_remain);
    }
    if ((online_weight > 0.0) == no_weight) {
        violations++;
        printf("property iter=%u online_weight=%.12f no_weight=%d\n", iter, online_weight,
               (int)no_weight);
    }
    for (size_t i = 0; i < count; i++) {
        const iems_ev_avg_pile_t *pile = &piles[i];
        const bool participating = pile->valid && !pile->offline && pile->need_kw > 0.0;
        if (!isfinite(weight[i]) || weight[i] < 0.0) {
            violations++;
            printf("property iter=%u weight[%zu]=%.12f invalid\n", iter, i, weight[i]);
        }
        if (!close_rel(weight[i], ref_weight[i])) {
            violations++;
            printf("property iter=%u weight[%zu]=%.12f reference=%.12f\n", iter, i, weight[i],
                   ref_weight[i]);
        }
        if (!pile->valid || pile->offline || pile->real_power_kw == 0.0) {
            if (weight[i] != 0.0) {
                violations++;
                printf("property iter=%u inactive pile[%zu] weight=%.12f\n", iter, i, weight[i]);
            }
        }
        if (!isfinite(assigned[i]) || assigned[i] < 0.0 || assigned[i] > pile->need_kw) {
            violations++;
            printf("property iter=%u assigned[%zu]=%.12f need=%.12f\n", iter, i, assigned[i],
                   pile->need_kw);
        }
        if (!close_rel(assigned[i], ref_assigned[i])) {
            violations++;
            printf("property iter=%u assigned[%zu]=%.12f reference=%.12f\n", iter, i, assigned[i],
                   ref_assigned[i]);
        }
        if (!participating && assigned[i] != 0.0) {
            violations++;
            printf("property iter=%u skipped pile[%zu] assigned=%.12f\n", iter, i, assigned[i]);
        }
    }
    return violations;
}

static void test_a7_property_10k(void **state) {
    (void)state;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const int violations = property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += (unsigned)violations;
        }
    }
    printf("A7 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_weight_and_first_pass),
        cmocka_unit_test(test_a1b_power_remain_does_not_decrement),
        cmocka_unit_test(test_a1c_extreme_legal_doubles),
        cmocka_unit_test(test_a1d_subnormal_avg_demand),
        cmocka_unit_test(test_a2_idle_pile),
        cmocka_unit_test(test_a3_no_weight),
        cmocka_unit_test(test_a4_zero_rated),
        cmocka_unit_test(test_a5_offline_pile_in_all_time),
        cmocka_unit_test(test_a6_bad_config),
        cmocka_unit_test(test_a6_legal_edges),
        cmocka_unit_test(test_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
