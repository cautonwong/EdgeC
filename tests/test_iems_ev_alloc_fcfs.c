/**
 * @file test_iems_ev_alloc_fcfs.c
 * @brief P5-03c behavior tests for the pure FCFS EV pile allocation.
 *
 * Expected values are derived from the ticket five-column spec and v3
 * evhub_management.c:43-95, never from a run of the implementation:
 *   A1: max time 20 > 10 so pile 1 runs first; power 80 (inside rated 80 and
 *       min 10), assigned min(80, 100) = 80, remain 20; pile 0 need 60 > rated
 *       50 -> power 50, assigned min(50, 20) = 20, remain 0 -> [20, 80].
 *   A2: need 2 < min 6 -> power 6, assigned 6, remain 94.
 *   A3: need 90 > rated 40 -> power 40, assigned 40, remain 60.
 *   A4: remain 100 - 30 = 70; pile 1 takes 70, pile 0 gets 0 -> [0, 70].
 *   A5: invalid / offline / need 0 piles get 0 and leave remain; the only
 *       participating pile takes 10, remain 90.
 *   A6/A7: max times tie at 9 (pile 0 via B, pile 1 via A) -> lower index
 *       first: pile 0 takes 8, pile 1 takes the remaining 2 -> [8, 2].
 *   A9: 10k generated groups; the oracle below is a second spec-derived
 *       implementation (selection sort, explicit index tie-break) and every
 *       case must match it exactly with 0 counterexamples.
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

#include "iems_ev_alloc_fcfs.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000

static iems_ev_pile_t pile_make(bool valid, bool offline, double need, double rated, double min,
                                int64_t time_a, int64_t time_b) {
    iems_ev_pile_t pile = {0};
    pile.valid = valid;
    pile.offline = offline;
    pile.need_kw = need;
    pile.rated_kw = rated;
    pile.min_kw = min;
    pile.charge_time_a_s = time_a;
    pile.charge_time_b_s = time_b;
    return pile;
}

static void print_pile(const iems_ev_pile_t *pile, size_t index) {
    printf("  pile[%zu] valid=%d offline=%d need=%.3f rated=%.3f min=%.3f timeA=%" PRId64
           " timeB=%" PRId64 "\n",
           index, (int)pile->valid, (int)pile->offline, pile->need_kw, pile->rated_kw, pile->min_kw,
           pile->charge_time_a_s, pile->charge_time_b_s);
}

static void print_assigned(const double *assigned, size_t count, double remain) {
    printf("  -> remain=%.3f assigned=[", remain);
    for (size_t i = 0; i < count; i++) {
        printf("%s%.3f", i == 0 ? "" : ", ", assigned[i]);
    }
    printf("]\n");
}

static iems_ev_alloc_status_t run_case(const char *tag, const iems_ev_pile_t *piles, size_t count,
                                       double limit_kw, double offline_kw, double *assigned,
                                       double *remaining) {
    iems_ev_alloc_input_t in = {0};
    in.piles = piles;
    in.count = count;
    in.limit_kw = limit_kw;
    in.offline_total_kw = offline_kw;
    in.assigned_kw = assigned;
    in.remaining_kw = remaining;

    printf("%s limit=%.3f offline=%.3f count=%zu\n", tag, limit_kw, offline_kw, count);
    for (size_t i = 0; i < count; i++) {
        print_pile(&piles[i], i);
    }
    iems_ev_alloc_status_t status = iems_ev_alloc_fcfs(&in);
    printf("  status=%d\n", (int)status);
    print_assigned(assigned, count, remaining != NULL ? *remaining : 0.0);
    return status;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

static void test_a1_sort_and_allocate(void **state) {
    (void)state;
    iems_ev_pile_t piles[2];
    piles[0] = pile_make(true, false, 60.0, 50.0, 5.0, 10, 0);
    piles[1] = pile_make(true, false, 80.0, 80.0, 10.0, 20, 0);
    double assigned[2] = {-1.0, -1.0};
    double remain = -1.0;

    assert_int_equal(run_case("A1", piles, 2, 100.0, 0.0, assigned, &remain), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 20.0, "A1 pile0");
    assert_close_msg(assigned[1], 80.0, "A1 pile1");
    assert_close_msg(remain, 0.0, "A1 remain");
}

static void test_a2_min_floor(void **state) {
    (void)state;
    iems_ev_pile_t piles[1];
    piles[0] = pile_make(true, false, 2.0, 100.0, 6.0, 1, 0);
    double assigned[1] = {-1.0};
    double remain = -1.0;

    assert_int_equal(run_case("A2", piles, 1, 100.0, 0.0, assigned, &remain), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 6.0, "A2 pile0");
    assert_close_msg(remain, 94.0, "A2 remain");
}

static void test_a3_rated_cap(void **state) {
    (void)state;
    iems_ev_pile_t piles[1];
    piles[0] = pile_make(true, false, 90.0, 40.0, 5.0, 1, 0);
    double assigned[1] = {-1.0};
    double remain = -1.0;

    assert_int_equal(run_case("A3", piles, 1, 100.0, 0.0, assigned, &remain), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 40.0, "A3 pile0");
    assert_close_msg(remain, 60.0, "A3 remain");
}

static void test_a4_offline_deduction(void **state) {
    (void)state;
    iems_ev_pile_t piles[2];
    piles[0] = pile_make(true, false, 60.0, 50.0, 5.0, 10, 0);
    piles[1] = pile_make(true, false, 80.0, 80.0, 10.0, 20, 0);
    double assigned[2] = {-1.0, -1.0};
    double remain = -1.0;

    assert_int_equal(run_case("A4", piles, 2, 100.0, 30.0, assigned, &remain), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 0.0, "A4 pile0");
    assert_close_msg(assigned[1], 70.0, "A4 pile1");
    assert_close_msg(remain, 0.0, "A4 remain");
}

static void test_a5_skip_piles(void **state) {
    (void)state;
    iems_ev_pile_t piles[4];
    piles[0] = pile_make(false, false, 50.0, 50.0, 0.0, 100, 0);
    piles[1] = pile_make(true, true, 50.0, 50.0, 0.0, 90, 0);
    piles[2] = pile_make(true, false, 0.0, 50.0, 0.0, 80, 0);
    piles[3] = pile_make(true, false, 10.0, 10.0, 0.0, 10, 0);
    double assigned[4] = {-1.0, -1.0, -1.0, -1.0};
    double remain = -1.0;

    assert_int_equal(run_case("A5", piles, 4, 100.0, 0.0, assigned, &remain), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 0.0, "A5 invalid");
    assert_close_msg(assigned[1], 0.0, "A5 offline");
    assert_close_msg(assigned[2], 0.0, "A5 zero need");
    assert_close_msg(assigned[3], 10.0, "A5 participating");
    assert_close_msg(remain, 90.0, "A5 remain");
}

static void test_a6_a7_shortage_and_tie_break(void **state) {
    (void)state;
    iems_ev_pile_t piles[2];
    piles[0] = pile_make(true, false, 8.0, 8.0, 0.0, 5, 9);
    piles[1] = pile_make(true, false, 8.0, 8.0, 0.0, 9, 0);
    double assigned[2] = {-1.0, -1.0};
    double remain = -1.0;

    assert_int_equal(run_case("A6/A7", piles, 2, 10.0, 0.0, assigned, &remain), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 8.0, "A6/A7 pile0 first on tie");
    assert_close_msg(assigned[1], 2.0, "A6/A7 pile1 gets the rest");
    assert_close_msg(remain, 0.0, "A6/A7 remain");
}

static void test_a8_bad_config(void **state) {
    (void)state;
    iems_ev_pile_t piles[2];
    piles[0] = pile_make(true, false, 10.0, 10.0, 0.0, 1, 0);
    piles[1] = pile_make(true, false, 10.0, 10.0, 0.0, 2, 0);
    iems_ev_alloc_input_t in = {0};
    double assigned[32];
    double remain = -1.0;

    printf("A8 NULL input\n");
    assert_int_equal(iems_ev_alloc_fcfs(NULL), IEMS_EV_ALLOC_BAD_CONFIG);

    printf("A8 NULL piles\n");
    for (size_t i = 0; i < 2; i++) assigned[i] = -1.0;
    remain = -1.0;
    in.piles = NULL;
    in.count = 2;
    in.limit_kw = 100.0;
    in.offline_total_kw = 0.0;
    in.assigned_kw = assigned;
    in.remaining_kw = &remain;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 piles NULL assigned0");
    assert_close_msg(assigned[1], 0.0, "A8 piles NULL assigned1");
    assert_close_msg(remain, 0.0, "A8 piles NULL remain");

    printf("A8 NULL assigned\n");
    remain = -1.0;
    in.piles = piles;
    in.assigned_kw = NULL;
    in.remaining_kw = &remain;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(remain, 0.0, "A8 assigned NULL remain");

    printf("A8 count=32 over the 31-pile cap\n");
    iems_ev_pile_t piles32[32];
    for (size_t i = 0; i < 32; i++) {
        piles32[i] = pile_make(true, false, 1.0, 1.0, 0.0, (int64_t)i, 0);
        assigned[i] = 1.0;
    }
    remain = -1.0;
    in.piles = piles32;
    in.count = 32;
    in.assigned_kw = assigned;
    in.remaining_kw = &remain;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    for (size_t i = 0; i < IEMS_EV_ALLOC_MAX_PILES; i++) {
        if (assigned[i] != 0.0) {
            printf("MISMATCH A8 count32 assigned[%zu]=%.3f\n", i, assigned[i]);
        }
        assert_true(assigned[i] == 0.0);
    }
    /* The rejected call must not write beyond the shared capacity, even
     * though the caller claims one more entry. */
    assert_close_msg(assigned[IEMS_EV_ALLOC_MAX_PILES], 1.0, "A8 count32 no write past cap");
    assert_close_msg(remain, 0.0, "A8 count32 remain");

    in.count = 2;
    in.piles = piles;
    in.assigned_kw = assigned;

    printf("A8 NaN limit\n");
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.limit_kw = NAN;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 NaN limit assigned0");
    assert_close_msg(assigned[1], 0.0, "A8 NaN limit assigned1");
    assert_close_msg(remain, 0.0, "A8 NaN limit remain");

    printf("A8 NaN need\n");
    piles[1].need_kw = NAN;
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.limit_kw = 100.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 NaN need assigned0");
    assert_close_msg(assigned[1], 0.0, "A8 NaN need assigned1");
    assert_close_msg(remain, 0.0, "A8 NaN need remain");
    piles[1].need_kw = 10.0;

    printf("A8 negative limit\n");
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.limit_kw = -0.5;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 negative limit assigned0");
    assert_close_msg(assigned[1], 0.0, "A8 negative limit assigned1");
    assert_close_msg(remain, 0.0, "A8 negative limit remain");

    printf("A8 negative min\n");
    piles[1].min_kw = -1.0;
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.limit_kw = 100.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 negative min assigned0");
    assert_close_msg(remain, 0.0, "A8 negative min remain");
    piles[1].min_kw = 0.0;

    printf("A8 NaN min\n");
    piles[1].min_kw = NAN;
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 NaN min assigned0");
    assert_close_msg(remain, 0.0, "A8 NaN min remain");
    piles[1].min_kw = 0.0;

    printf("A8 NaN offline_total\n");
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.offline_total_kw = NAN;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 NaN offline assigned0");
    assert_close_msg(remain, 0.0, "A8 NaN offline remain");
    in.offline_total_kw = 0.0;

    printf("A8 negative offline total\n");
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.limit_kw = 100.0;
    in.offline_total_kw = -1.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 negative offline assigned0");
    assert_close_msg(assigned[1], 0.0, "A8 negative offline assigned1");
    assert_close_msg(remain, 0.0, "A8 negative offline remain");

    printf("A8 non-finite rated\n");
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    in.offline_total_kw = 0.0;
    piles[0].rated_kw = INFINITY;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 inf rated assigned0");
    assert_close_msg(remain, 0.0, "A8 inf rated remain");
    piles[0].rated_kw = 10.0;

    printf("A8 negative rated (keeps the non-negative-assigned invariant)\n");
    assigned[0] = assigned[1] = -1.0;
    remain = -1.0;
    piles[0].rated_kw = -5.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A8 negative rated assigned0");
    assert_close_msg(remain, 0.0, "A8 negative rated remain");
    piles[0].rated_kw = 10.0;
}

static void test_a8_legal_edges(void **state) {
    (void)state;
    iems_ev_pile_t pile = pile_make(true, false, 10.0, 10.0, 0.0, 1, 0);
    double slot = -1.0;
    double remain = -1.0;
    iems_ev_alloc_input_t in = {0};
    in.piles = &pile;
    in.count = 0;
    in.limit_kw = 50.0;
    in.offline_total_kw = 0.0;
    in.assigned_kw = &slot;
    in.remaining_kw = &remain;

    printf("A8 count=0 is OK; remaining follows invariant 1 (limit - offline)\n");
    in.limit_kw = 50.0;
    in.offline_total_kw = 50.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_OK);
    assert_close_msg(remain, 0.0, "A8 count0 limit==offline remain");
    remain = -1.0;
    in.limit_kw = 50.0;
    in.offline_total_kw = 0.0;
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_OK);
    assert_close_msg(remain, 50.0, "A8 count0 limit>0 remain per invariant 1");

    iems_ev_pile_t piles[2];
    piles[0] = pile_make(true, false, 60.0, 50.0, 5.0, 10, 0);
    piles[1] = pile_make(true, false, 80.0, 80.0, 10.0, 20, 0);
    double assigned[2] = {-1.0, -1.0};
    in.piles = piles;
    in.count = 2;
    in.limit_kw = 100.0;
    in.assigned_kw = assigned;
    in.remaining_kw = NULL;

    printf("A8 remaining_kw NULL is OK\n");
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_OK);
    assert_close_msg(assigned[0], 20.0, "A8 remaining NULL assigned0");
    assert_close_msg(assigned[1], 80.0, "A8 remaining NULL assigned1");
}

/* A10: v3 covers 31 charging-pile slots, so a full 31-pile table allocates. */
static void test_a10_max_piles_accepts_31(void **state) {
    (void)state;
    iems_ev_pile_t piles[31];
    double assigned[31];
    double remain = -1.0;
    for (size_t i = 0; i < 31; i++) {
        piles[i] = pile_make(true, false, 1.0, 10.0, 0.0, (int64_t)i, 0);
        assigned[i] = -1.0;
    }
    iems_ev_alloc_input_t in = {0};
    in.piles = piles;
    in.count = 31;
    in.limit_kw = 31.0;
    in.offline_total_kw = 0.0;
    in.assigned_kw = assigned;
    in.remaining_kw = &remain;

    printf("A10 MAX=%d count=31\n", IEMS_EV_ALLOC_MAX_PILES);
    assert_int_equal(iems_ev_alloc_fcfs(&in), IEMS_EV_ALLOC_OK);
    for (size_t i = 0; i < 31; i++) {
        assert_close_msg(assigned[i], 1.0, "A10 count31 assigned");
    }
    assert_close_msg(remain, 0.0, "A10 count31 remain");
}

/* ---------------------------------------------------------------- A9 */
/* Independent spec model: selection sort over indices with an explicit
 * descending-time / ascending-index tie-break, then the three-branch power
 * rule from ticket rule 4. Kept separate from the implementation's insertion
 * sort so a sort bug in either one shows up as a mismatch. */

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ULL;
}

static int64_t pile_max_time(const iems_ev_pile_t *pile) {
    return pile->charge_time_a_s > pile->charge_time_b_s ? pile->charge_time_a_s
                                                         : pile->charge_time_b_s;
}

static double pick_from(const double *values, size_t count) {
    return values[rng_next() % count];
}

static double random_kw(void) {
    return (double)(rng_next() % 2000001ULL) / 1000.0;
}

static void generate_case(unsigned iter, iems_ev_pile_t piles[IEMS_EV_ALLOC_MAX_PILES],
                          size_t *count, double *limit_kw, double *offline_kw) {
    static const double kNeed[] = {-6.0, -1.0, 0.0,  1e-9, 0.001, 0.5,  1.0,  2.0,   5.0,
                                   6.0,  7.0,  10.0, 30.0, 50.0,  60.0, 80.0, 100.0, 1000.0};
    static const double kRating[] = {0.0,  1e-9, 0.001, 0.5,  1.0,   2.0,   6.0,   10.0,
                                     30.0, 50.0, 60.0,  80.0, 100.0, 300.0, 1000.0};
    static const double kLimit[] = {0.0, 1e-9, 0.5, 6.0, 10.0, 50.0, 100.0, 1000.0};
    static const int64_t kTimes[] = {-5, -1, 0, 1, 5, 10, 20, 60, 100, 3600};
    const size_t time_count = sizeof(kTimes) / sizeof(kTimes[0]);

    size_t n;
    if (iter % 1000u == 0u) {
        n = IEMS_EV_ALLOC_MAX_PILES;
    } else if (iter % 997u == 0u) {
        n = 1;
    } else if (iter % 991u == 0u) {
        n = 0;
    } else {
        n = (size_t)(rng_next() % (IEMS_EV_ALLOC_MAX_PILES + 1u));
    }
    *count = n;

    for (size_t i = 0; i < n; i++) {
        const bool valid = (rng_next() & 1u) != 0u;
        const bool offline = (rng_next() % 4u) == 0u;
        double need = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNeed, 18);
        double rated = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kRating, 15);
        double min = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kRating, 15);
        int64_t time_b = kTimes[rng_next() % time_count];
        int64_t time_a = (rng_next() % 2u) == 0u ? time_b : kTimes[rng_next() % time_count];
        piles[i] = pile_make(valid, offline, need, rated, min, time_a, time_b);
    }

    *limit_kw = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kLimit, 8);
    *offline_kw = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kLimit, 8);
}

static void reference_alloc(const iems_ev_pile_t *piles, size_t count, double limit_kw,
                            double offline_kw, double assigned[IEMS_EV_ALLOC_MAX_PILES],
                            double power_ref[IEMS_EV_ALLOC_MAX_PILES],
                            double remain_before[IEMS_EV_ALLOC_MAX_PILES], double *remain_out) {
    size_t order[IEMS_EV_ALLOC_MAX_PILES];
    for (size_t i = 0; i < count; i++) {
        order[i] = i;
        assigned[i] = 0.0;
        power_ref[i] = 0.0;
        remain_before[i] = 0.0;
    }

    for (size_t i = 0; i < count; i++) {
        size_t best = i;
        for (size_t j = i + 1; j < count; j++) {
            const int64_t time_j = pile_max_time(&piles[order[j]]);
            const int64_t time_best = pile_max_time(&piles[order[best]]);
            if (time_j > time_best || (time_j == time_best && order[j] < order[best])) {
                best = j;
            }
        }
        const size_t swap = order[i];
        order[i] = order[best];
        order[best] = swap;
    }

    double remain = limit_kw - offline_kw;
    if (remain < 0.0) remain = 0.0;
    for (size_t k = 0; k < count && remain > 0.0; k++) {
        const size_t i = order[k];
        const iems_ev_pile_t *pile = &piles[i];
        if (!pile->valid || pile->offline || !(pile->need_kw > 0.0)) continue;
        double power = pile->need_kw;
        if (power > pile->rated_kw) {
            power = pile->rated_kw;
        } else if (power < pile->min_kw) {
            power = pile->min_kw;
        }
        power_ref[i] = power;
        remain_before[i] = remain;
        const double give = power < remain ? power : remain;
        assigned[i] = give;
        remain -= give;
    }
    *remain_out = remain;
}

static int property_case(unsigned iter) {
    iems_ev_pile_t piles[IEMS_EV_ALLOC_MAX_PILES];
    size_t count = 0;
    double limit_kw = 0.0;
    double offline_kw = 0.0;
    double assigned[IEMS_EV_ALLOC_MAX_PILES];
    double assigned_again[IEMS_EV_ALLOC_MAX_PILES];
    double reference[IEMS_EV_ALLOC_MAX_PILES];
    double power_ref[IEMS_EV_ALLOC_MAX_PILES];
    double remain_before[IEMS_EV_ALLOC_MAX_PILES];
    int violations = 0;

    generate_case(iter, piles, &count, &limit_kw, &offline_kw);
    for (size_t i = 0; i < IEMS_EV_ALLOC_MAX_PILES; i++) {
        assigned[i] = -12345.0;
        assigned_again[i] = -12345.0;
    }

    iems_ev_alloc_input_t in = {0};
    in.piles = piles;
    in.count = count;
    in.limit_kw = limit_kw;
    in.offline_total_kw = offline_kw;
    in.assigned_kw = assigned;
    double remain = -1.0;
    in.remaining_kw = &remain;
    const iems_ev_alloc_status_t status = iems_ev_alloc_fcfs(&in);

    in.assigned_kw = assigned_again;
    double remain_again = -1.0;
    in.remaining_kw = &remain_again;
    const iems_ev_alloc_status_t status_again = iems_ev_alloc_fcfs(&in);

    double reference_remain = -1.0;
    reference_alloc(piles, count, limit_kw, offline_kw, reference, power_ref, remain_before,
                    &reference_remain);

    const double initial = limit_kw - offline_kw > 0.0 ? limit_kw - offline_kw : 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) sum += assigned[i];

    if (status != IEMS_EV_ALLOC_OK || status_again != IEMS_EV_ALLOC_OK) {
        violations++;
        printf("property iter=%u status=%d/%d\n", iter, (int)status, (int)status_again);
    }
    if (memcmp(assigned, assigned_again, count * sizeof(assigned[0])) != 0 ||
        remain != remain_again) {
        violations++;
        printf("property iter=%u not deterministic: remain=%.12f/%.12f\n", iter, remain,
               remain_again);
    }
    if (fabs(sum + remain - initial) > 1e-9 * (1.0 + fabs(initial))) {
        violations++;
        printf("property iter=%u sum=%.12f remain=%.12f initial=%.12f\n", iter, sum, remain,
               initial);
    }
    if (fabs(remain - reference_remain) > EPS) {
        violations++;
        printf("property iter=%u remain=%.12f reference=%.12f\n", iter, remain, reference_remain);
    }

    for (size_t i = 0; i < count; i++) {
        const bool participating = piles[i].valid && !piles[i].offline && piles[i].need_kw > 0.0;
        if (!isfinite(assigned[i])) {
            violations++;
            printf("property iter=%u assigned[%zu] not finite\n", iter, i);
        }
        if (assigned[i] < 0.0) {
            violations++;
            printf("property iter=%u assigned[%zu]=%.12f negative\n", iter, i, assigned[i]);
        }
        if (!participating && assigned[i] != 0.0) {
            violations++;
            printf("property iter=%u skipped pile[%zu] assigned=%.12f\n", iter, i, assigned[i]);
        }
        if (participating && assigned[i] > fmax(power_ref[i], remain_before[i]) + EPS) {
            violations++;
            printf(
                "property iter=%u pile[%zu] assigned=%.12f > max(power=%.12f, "
                "remain_before=%.12f)\n",
                iter, i, assigned[i], power_ref[i], remain_before[i]);
        }
        if (fabs(assigned[i] - reference[i]) > EPS) {
            violations++;
            printf("property iter=%u pile[%zu] assigned=%.12f reference=%.12f\n", iter, i,
                   assigned[i], reference[i]);
        }
    }
    return violations;
}

static void test_a9_property_10k(void **state) {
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
    printf("A9 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_sort_and_allocate),
        cmocka_unit_test(test_a2_min_floor),
        cmocka_unit_test(test_a3_rated_cap),
        cmocka_unit_test(test_a4_offline_deduction),
        cmocka_unit_test(test_a5_skip_piles),
        cmocka_unit_test(test_a6_a7_shortage_and_tie_break),
        cmocka_unit_test(test_a8_bad_config),
        cmocka_unit_test(test_a8_legal_edges),
        cmocka_unit_test(test_a10_max_piles_accepts_31),
        cmocka_unit_test(test_a9_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
