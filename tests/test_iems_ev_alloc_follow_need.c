/**
 * @file test_iems_ev_alloc_follow_need.c
 * @brief P5-03c behavior tests for the pure FOLLOW_NEED EV allocation.
 *
 * Expected values come from the ticket five-column spec and v3
 * evhub_management.c:737-771, never from a run of the implementation:
 *   A1: total_need 10+30 = 40. Pile 0 ratio 10/40 = 0.25, power 25 (rated 50,
 *       min 0) -> 25. Pile 1 ratio 30/40 = 0.75, power 75 > rated 20 -> 20.
 *       Output [25, 20].
 *   A2: total_need 1+99 = 100, limit 100. Pile 0 ratio 0.01, power 1 < min 5
 *       -> 0, not 5. Pile 1 ratio 0.99, power 99 (rated 1000, min 0) -> 99.
 *       Output [0, 99].
 *   A3: the idle branch gives min. need 0 -> 5; limit 0 with need 10 -> 5;
 *       total_need 0 with minima 5 and 7 -> [5, 7].
 *   A4: total_need 90+10 = 100, limit 200. Pile 0 ratio 0.9, power 180 >
 *       rated 50 -> 50. Pile 1 ratio 0.1, power 20 (rated 100) -> 20.
 *       Output [50, 20].
 *   A5: online need 10 only; offline need 30 and invalid need 30 do not enter
 *       total_need. Pile 0 ratio 1, power 100 > rated 50 -> 50; the other two
 *       are 0. Including the offline need in the total would give pile 0
 *       100*10/70 = 14.285714, so this vector is live.
 *   A6: need == total -> power == limit (30); power == rated (30) is not
 *       capped to a different value; power == min (30) is kept because the
 *       below-min test is strict.
 *   A7: every BAD_CONFIG trigger zeroes assigned and never writes piles;
 *       count 31 is legal, 32 is not; count 0 is legal; negative limit/rated/
 *       min and non-finite values are rejected. A finite negative need is
 *       legal: it enters total_need raw and its pile takes the idle branch.
 *   A8: 10k generated groups against an independent spec model, plus
 *       invariants and determinism; 0 counterexamples required.
 *   A9 (ticket EV-fix-2 A2): raw total: A need 50, B need -20, limit 100.
 *       total_need 30; A = 100*50/30 = 166.666667 (under rated 200); B takes
 *       the idle branch at min 1.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_ev_alloc_follow_need.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000

static iems_ev_need_pile_t pile_make(bool valid, bool offline, double need, double rated,
                                     double min) {
    iems_ev_need_pile_t pile = {0};
    pile.valid = valid;
    pile.offline = offline;
    pile.need_kw = need;
    pile.rated_kw = rated;
    pile.min_kw = min;
    return pile;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

/* Property comparisons use a relative tolerance: generated ratios can move the
 * last bits between the implementation and the independently written model. */
static bool close_rel(double actual, double expected) {
    return isfinite(actual) && fabs(actual - expected) <= EPS * fmax(1.0, fabs(expected));
}

/* Spec-derived per-pile log: inputs, total_need, ratio, raw power and final
 * assigned. The asserted literals in each test are still hand-derived. */
static void print_inputs(const char *tag, const iems_ev_need_pile_t *piles, size_t count,
                         double limit, double total) {
    printf("%s count=%zu limit=%.6g total_need=%.6g\n", tag, count, limit, total);
    for (size_t i = 0; i < count; i++) {
        printf("  in pile[%zu] valid=%d offline=%d need=%.6g rated=%.6g min=%.6g\n", i,
               (int)piles[i].valid, (int)piles[i].offline, piles[i].need_kw, piles[i].rated_kw,
               piles[i].min_kw);
    }
}

static iems_ev_need_status_t run_need(const char *tag, const iems_ev_need_pile_t *piles,
                                      size_t count, double limit, double *assigned) {
    double total = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) total += piles[i].need_kw;
    }
    print_inputs(tag, piles, count, limit, total);

    iems_ev_alloc_need_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.assigned_kw = assigned;
    const iems_ev_need_status_t status = iems_ev_alloc_follow_need(&io);
    printf("  status=%d\n", (int)status);
    for (size_t i = 0; i < count; i++) {
        const iems_ev_need_pile_t *pile = &piles[i];
        double ratio = 0.0;
        double power = 0.0;
        if (pile->valid && !pile->offline && pile->need_kw > 0.0 && limit > 0.0 && total > 0.0) {
            ratio = pile->need_kw / total;
            power = limit * ratio;
        }
        printf("  out pile[%zu] ratio=%.9g power=%.9g assigned=%.9g\n", i, ratio, power,
               assigned[i]);
    }
    return status;
}

static void test_a1_ratio_and_rated_cap(void **state) {
    (void)state;
    const iems_ev_need_pile_t piles[2] = {
        pile_make(true, false, 10.0, 50.0, 0.0),
        pile_make(true, false, 30.0, 20.0, 0.0),
    };
    double assigned[2] = {-1.0, -1.0};

    printf("A1 ratio 10/40=0.25 -> 25; ratio 30/40=0.75 -> 75 capped at rated 20\n");
    assert_int_equal(run_need("A1", piles, 2, 100.0, assigned), IEMS_EV_NEED_OK);
    assert_close_msg(assigned[0], 25.0, "A1 assigned0");
    assert_close_msg(assigned[1], 20.0, "A1 assigned1 rated cap");
}

static void test_a2_below_min_is_zero(void **state) {
    (void)state;
    const iems_ev_need_pile_t piles[2] = {
        pile_make(true, false, 1.0, 50.0, 5.0),
        pile_make(true, false, 99.0, 1000.0, 0.0),
    };
    double assigned[2] = {-1.0, -1.0};

    printf("A2 power 1 < min 5 -> 0 (not min); power 99 stays\n");
    assert_int_equal(run_need("A2", piles, 2, 100.0, assigned), IEMS_EV_NEED_OK);
    assert_close_msg(assigned[0], 0.0, "A2 below min writes 0");
    assert_close_msg(assigned[1], 99.0, "A2 above min keeps power");
}

static void test_a3_idle_gives_min(void **state) {
    (void)state;
    const iems_ev_need_pile_t zero_need[1] = {pile_make(true, false, 0.0, 10.0, 5.0)};
    const iems_ev_need_pile_t zero_limit[1] = {pile_make(true, false, 10.0, 50.0, 5.0)};
    const iems_ev_need_pile_t zero_total[2] = {
        pile_make(true, false, 0.0, 10.0, 5.0),
        pile_make(true, false, 0.0, 20.0, 7.0),
    };
    double assigned_zero_need[1] = {-1.0};
    double assigned_zero_limit[1] = {-1.0};
    double assigned_zero_total[2] = {-1.0, -1.0};

    printf("A3 need 0 -> min 5\n");
    assert_int_equal(run_need("A3a", zero_need, 1, 100.0, assigned_zero_need), IEMS_EV_NEED_OK);
    assert_close_msg(assigned_zero_need[0], 5.0, "A3a need 0 gives min");

    printf("A3 limit 0 -> min 5\n");
    assert_int_equal(run_need("A3b", zero_limit, 1, 0.0, assigned_zero_limit), IEMS_EV_NEED_OK);
    assert_close_msg(assigned_zero_limit[0], 5.0, "A3b limit 0 gives min");

    printf("A3 total_need 0 -> each pile's min\n");
    assert_int_equal(run_need("A3c", zero_total, 2, 100.0, assigned_zero_total), IEMS_EV_NEED_OK);
    assert_close_msg(assigned_zero_total[0], 5.0, "A3c pile0 min");
    assert_close_msg(assigned_zero_total[1], 7.0, "A3c pile1 min");
}

static void test_a4_rated_cap(void **state) {
    (void)state;
    const iems_ev_need_pile_t piles[2] = {
        pile_make(true, false, 90.0, 50.0, 0.0),
        pile_make(true, false, 10.0, 100.0, 0.0),
    };
    double assigned[2] = {-1.0, -1.0};

    printf("A4 ratio 90/100=0.9 -> 180 capped at rated 50; ratio 10/100=0.1 -> 20\n");
    assert_int_equal(run_need("A4", piles, 2, 200.0, assigned), IEMS_EV_NEED_OK);
    assert_close_msg(assigned[0], 50.0, "A4 assigned0 rated cap");
    assert_close_msg(assigned[1], 20.0, "A4 assigned1 uncapped");
}

static void test_a5_skips_invalid_and_offline(void **state) {
    (void)state;
    const iems_ev_need_pile_t piles[3] = {
        pile_make(true, false, 10.0, 50.0, 0.0),
        pile_make(true, true, 30.0, 20.0, 0.0),
        pile_make(false, false, 30.0, 20.0, 0.0),
    };
    double assigned[3] = {-1.0, -1.0, -1.0};

    printf("A5 total_need excludes offline and invalid: 10 only -> power 100 > rated 50\n");
    assert_int_equal(run_need("A5", piles, 3, 100.0, assigned), IEMS_EV_NEED_OK);
    assert_close_msg(assigned[0], 50.0, "A5 online pile sees total 10, not 70");
    assert_close_msg(assigned[1], 0.0, "A5 offline pile is 0");
    assert_close_msg(assigned[2], 0.0, "A5 invalid pile is 0");
}

static void test_a6_strict_boundaries(void **state) {
    (void)state;
    const iems_ev_need_pile_t at_total[1] = {pile_make(true, false, 10.0, 100.0, 0.0)};
    const iems_ev_need_pile_t at_rated[1] = {pile_make(true, false, 10.0, 30.0, 0.0)};
    const iems_ev_need_pile_t at_min[1] = {pile_make(true, false, 10.0, 100.0, 30.0)};
    double assigned_at_total[1] = {-1.0};
    double assigned_at_rated[1] = {-1.0};
    double assigned_at_min[1] = {-1.0};

    printf("A6 need == total -> power == limit 30\n");
    assert_int_equal(run_need("A6a", at_total, 1, 30.0, assigned_at_total), IEMS_EV_NEED_OK);
    assert_close_msg(assigned_at_total[0], 30.0, "A6a power == limit");

    printf("A6 power == rated 30 is not below the cap\n");
    assert_int_equal(run_need("A6b", at_rated, 1, 30.0, assigned_at_rated), IEMS_EV_NEED_OK);
    assert_close_msg(assigned_at_rated[0], 30.0, "A6b power == rated");

    printf("A6 power == min 30 is kept; the below-min test is strict\n");
    assert_int_equal(run_need("A6c", at_min, 1, 30.0, assigned_at_min), IEMS_EV_NEED_OK);
    assert_close_msg(assigned_at_min[0], 30.0, "A6c power == min kept");
}

/* Ticket EV-fix-2 A2: v3 adds every online need into total_PCU_need_power
 * without a positivity test (v3:683), so B's -20 lowers the denominator:
 * A = 100 * 50/30 = 166.666667 (under rated 200); B fails the need > 0 gate
 * and takes the idle branch at min 1. */
static void test_a9_negative_need_raw_sum(void **state) {
    (void)state;
    const iems_ev_need_pile_t piles[2] = {
        pile_make(true, false, 50.0, 200.0, 1.0),
        pile_make(true, false, -20.0, 200.0, 1.0),
    };
    double assigned[2] = {-1.0, -1.0};

    assert_int_equal(run_need("A9", piles, 2, 100.0, assigned), IEMS_EV_NEED_OK);
    assert_close_msg(assigned[0], 100.0 * (50.0 / 30.0), "A9 A raw ratio share");
    assert_close_msg(assigned[1], 1.0, "A9 B idle branch min");
}

typedef enum {
    BAD_LIMIT_NAN,
    BAD_LIMIT_INF,
    BAD_LIMIT_NEG,
    BAD_NEED_NAN,
    BAD_NEED_INF,
    BAD_RATED_NAN,
    BAD_RATED_INF,
    BAD_RATED_NEG,
    BAD_MIN_NAN,
    BAD_MIN_INF,
    BAD_MIN_NEG,
    BAD_KIND_COUNT
} bad_kind_t;

static const char *bad_kind_name(bad_kind_t kind) {
    static const char *const names[BAD_KIND_COUNT] = {
        "limit NaN", "limit +Inf", "limit negative", "need NaN", "need +Inf",
        "rated NaN", "rated +Inf", "rated negative", "min NaN",  "min +Inf", "min negative",
    };
    return names[kind];
}

static void apply_bad(bad_kind_t kind, iems_ev_alloc_need_io_t *io, iems_ev_need_pile_t *piles) {
    switch (kind) {
        case BAD_LIMIT_NAN:
            io->limit_kw = NAN;
            break;
        case BAD_LIMIT_INF:
            io->limit_kw = INFINITY;
            break;
        case BAD_LIMIT_NEG:
            io->limit_kw = -1.0;
            break;
        case BAD_NEED_NAN:
            piles[1].need_kw = NAN;
            break;
        case BAD_NEED_INF:
            piles[1].need_kw = INFINITY;
            break;
        case BAD_RATED_NAN:
            piles[1].rated_kw = NAN;
            break;
        case BAD_RATED_INF:
            piles[1].rated_kw = INFINITY;
            break;
        case BAD_RATED_NEG:
            piles[1].rated_kw = -1.0;
            break;
        case BAD_MIN_NAN:
            piles[1].min_kw = NAN;
            break;
        case BAD_MIN_INF:
            piles[1].min_kw = INFINITY;
            break;
        case BAD_MIN_NEG:
            piles[1].min_kw = -1.0;
            break;
        case BAD_KIND_COUNT:
            break;
    }
}

static void test_a7_bad_config(void **state) {
    (void)state;
    const iems_ev_need_pile_t base[2] = {
        pile_make(true, false, 10.0, 50.0, 0.0),
        pile_make(true, false, 30.0, 40.0, 0.0),
    };

    printf("A7 NULL io\n");
    assert_int_equal(iems_ev_alloc_follow_need(NULL), IEMS_EV_NEED_BAD_CONFIG);

    for (int kind = 0; kind < BAD_KIND_COUNT; kind++) {
        iems_ev_need_pile_t piles[2];
        memcpy(piles, base, sizeof(piles));
        double assigned[2] = {-1.0, -1.0};
        iems_ev_alloc_need_io_t io = {0};
        io.piles = piles;
        io.count = 2;
        io.limit_kw = 100.0;
        io.assigned_kw = assigned;
        apply_bad((bad_kind_t)kind, &io, piles);
        iems_ev_need_pile_t before[2];
        memcpy(before, piles, sizeof(before));

        printf("A7 %s\n", bad_kind_name((bad_kind_t)kind));
        assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_BAD_CONFIG);
        assert_close_msg(assigned[0], 0.0, "A7 assigned0 zeroed");
        assert_close_msg(assigned[1], 0.0, "A7 assigned1 zeroed");
        assert_memory_equal(piles, before, sizeof(before));
    }

    double assigned[2] = {-1.0, -1.0};
    iems_ev_alloc_need_io_t io = {0};
    io.count = 2;
    io.limit_kw = 100.0;
    io.assigned_kw = assigned;

    printf("A7 NULL piles\n");
    io.piles = NULL;
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_BAD_CONFIG);
    assert_close_msg(assigned[0], 0.0, "A7 NULL piles assigned0");
    assert_close_msg(assigned[1], 0.0, "A7 NULL piles assigned1");

    printf("A7 NULL assigned_kw\n");
    io.piles = base;
    io.assigned_kw = NULL;
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_BAD_CONFIG);

    printf("A7 count 32 over the 31-pile cap\n");
    iems_ev_need_pile_t piles32[32];
    double assigned32[32];
    for (size_t i = 0; i < 32; i++) {
        piles32[i] = pile_make(true, false, 1.0, 10.0, 0.0);
        assigned32[i] = -1.0;
    }
    io.piles = piles32;
    io.count = 32;
    io.assigned_kw = assigned32;
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_BAD_CONFIG);
    for (size_t i = 0; i < IEMS_EV_NEED_MAX_PILES; i++) {
        assert_close_msg(assigned32[i], 0.0, "A7 count32 assigned zeroed");
    }
    assert_close_msg(assigned32[IEMS_EV_NEED_MAX_PILES], -1.0, "A7 count32 no write past cap");
}

static void test_a7_legal_edges(void **state) {
    (void)state;
    const iems_ev_need_pile_t base[2] = {
        pile_make(true, false, 10.0, 50.0, 0.0),
        pile_make(true, false, 30.0, 40.0, 0.0),
    };
    iems_ev_need_pile_t piles30[30];
    double assigned30[30];
    for (size_t i = 0; i < 30; i++) {
        piles30[i] = pile_make(true, false, 1.0, 10.0, 0.0);
        assigned30[i] = -1.0;
    }
    iems_ev_alloc_need_io_t io = {0};
    io.piles = piles30;
    io.count = 30;
    io.limit_kw = 30.0;
    io.assigned_kw = assigned30;

    printf("A7 count=30 is legal; total_need 30, limit 30 -> each 1\n");
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_OK);
    for (size_t i = 0; i < 30; i++) {
        assert_close_msg(assigned30[i], 1.0, "A7 count30 assigned");
    }

    iems_ev_need_pile_t piles31[31];
    double assigned31[31];
    for (size_t i = 0; i < 31; i++) {
        piles31[i] = pile_make(true, false, 1.0, 10.0, 0.0);
        assigned31[i] = -1.0;
    }
    io.piles = piles31;
    io.count = 31;
    io.limit_kw = 31.0;
    io.assigned_kw = assigned31;

    printf("A7 MAX=%d count=31 is legal; total_need 31, limit 31 -> each 1\n",
           IEMS_EV_NEED_MAX_PILES);
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_OK);
    for (size_t i = 0; i < 31; i++) {
        assert_close_msg(assigned31[i], 1.0, "A7 count31 assigned");
    }

    printf("A7 count=0 is OK and writes nothing\n");
    double slot = -7.0;
    io.piles = base;
    io.count = 0;
    io.assigned_kw = &slot;
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_OK);
    assert_close_msg(slot, -7.0, "A7 count0 leaves assigned");

    printf("A7 count=0 with NULL piles is still BAD_CONFIG\n");
    io.piles = NULL;
    assert_int_equal(iems_ev_alloc_follow_need(&io), IEMS_EV_NEED_BAD_CONFIG);
    assert_close_msg(slot, -7.0, "A7 count0 NULL piles writes nothing");
}

/* ---------------------------------------------------------------- A8 */
/* Independent spec model: recomputes total_need and the two branches from
 * ticket rules 2-4 with its own traversal. The implementation and the model
 * read the same spec, so the hand vectors above remain the independent
 * expectation; this model scales the invariant checks to 10k groups. */

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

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

static void generate_case(unsigned iter, iems_ev_need_pile_t piles[IEMS_EV_NEED_MAX_PILES],
                          size_t *count, double *limit) {
    static const double kNeed[] = {0.0,  1e-9, 0.001, 0.5,  1.0,  2.0,   5.0,
                                   10.0, 20.0, 30.0,  50.0, 80.0, 100.0, 1000.0};
    static const double kRated[] = {0.0,  1e-9, 0.001, 0.5,   1.0,   2.0,   5.0,
                                    10.0, 20.0, 40.0,  100.0, 300.0, 1000.0};
    static const double kMin[] = {0.0, 1e-9, 0.001, 0.5,  1.0,  2.0,
                                  5.0, 10.0, 20.0,  30.0, 50.0, 100.0};
    static const double kLimit[] = {0.0, 1e-9, 0.5, 6.0, 10.0, 50.0, 100.0, 200.0, 1000.0};
    const size_t need_count = sizeof(kNeed) / sizeof(kNeed[0]);
    const size_t rated_count = sizeof(kRated) / sizeof(kRated[0]);
    const size_t min_count = sizeof(kMin) / sizeof(kMin[0]);
    const size_t limit_count = sizeof(kLimit) / sizeof(kLimit[0]);

    size_t n;
    if (iter % 1000u == 0u) {
        n = IEMS_EV_NEED_MAX_PILES;
    } else if (iter % 997u == 0u) {
        n = 1;
    } else if (iter % 991u == 0u) {
        n = 0;
    } else {
        n = (size_t)(rng_next() % (IEMS_EV_NEED_MAX_PILES + 1u));
    }
    *count = n;
    for (size_t i = 0; i < n; i++) {
        const bool valid = (rng_next() & 1u) != 0u;
        const bool is_offline = (rng_next() % 4u) == 0u;
        const double need = (rng_next() % 3u) == 0u ? random_kw() : pick(kNeed, need_count);
        const double rated = (rng_next() % 3u) == 0u ? random_kw() : pick(kRated, rated_count);
        const double min = (rng_next() % 3u) == 0u ? random_kw() : pick(kMin, min_count);
        piles[i] = pile_make(valid, is_offline, need, rated, min);
    }
    *limit = (rng_next() % 3u) == 0u ? random_kw() : pick(kLimit, limit_count);
}

static void reference_need(const iems_ev_need_pile_t *piles, size_t count, double limit,
                           double ref_assigned[IEMS_EV_NEED_MAX_PILES]) {
    double total = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) total += piles[i].need_kw;
    }
    for (size_t i = 0; i < count; i++) {
        const iems_ev_need_pile_t *pile = &piles[i];
        if (!pile->valid || pile->offline) {
            ref_assigned[i] = 0.0;
            continue;
        }
        double power;
        if (pile->need_kw > 0.0 && limit > 0.0 && total > 0.0) {
            const double ratio = pile->need_kw / total;
            power = limit * ratio;
            if (power > pile->rated_kw) {
                power = pile->rated_kw;
            } else if (power < pile->min_kw) {
                power = 0.0;
            }
        } else {
            power = pile->min_kw;
        }
        ref_assigned[i] = power;
    }
}

static int property_case(unsigned iter) {
    iems_ev_need_pile_t piles[IEMS_EV_NEED_MAX_PILES] = {0};
    iems_ev_need_pile_t before[IEMS_EV_NEED_MAX_PILES] = {0};
    double assigned[IEMS_EV_NEED_MAX_PILES];
    double assigned_again[IEMS_EV_NEED_MAX_PILES];
    double ref_assigned[IEMS_EV_NEED_MAX_PILES] = {0};
    size_t count = 0;
    double limit = 0.0;
    int violations = 0;

    generate_case(iter, piles, &count, &limit);
    memcpy(before, piles, sizeof(piles));
    for (size_t i = 0; i < IEMS_EV_NEED_MAX_PILES; i++) {
        assigned[i] = -12345.0;
        assigned_again[i] = -12345.0;
    }

    iems_ev_alloc_need_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.assigned_kw = assigned;
    const iems_ev_need_status_t status = iems_ev_alloc_follow_need(&io);

    io.assigned_kw = assigned_again;
    const iems_ev_need_status_t status_again = iems_ev_alloc_follow_need(&io);

    reference_need(piles, count, limit, ref_assigned);

    double total = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) total += piles[i].need_kw;
    }

    if (status != IEMS_EV_NEED_OK || status_again != IEMS_EV_NEED_OK) {
        violations++;
        printf("property iter=%u status=%d/%d\n", iter, (int)status, (int)status_again);
    }
    if (memcmp(assigned, assigned_again, count * sizeof(assigned[0])) != 0) {
        violations++;
        printf("property iter=%u not deterministic\n", iter);
    }
    if (memcmp(piles, before, count * sizeof(piles[0])) != 0) {
        violations++;
        printf("property iter=%u piles mutated\n", iter);
    }

    for (size_t i = 0; i < count; i++) {
        const iems_ev_need_pile_t *pile = &piles[i];
        const bool participating = pile->valid && !pile->offline;
        if (!close_rel(assigned[i], ref_assigned[i])) {
            violations++;
            printf("property iter=%u assigned[%zu]=%.12f reference=%.12f\n", iter, i, assigned[i],
                   ref_assigned[i]);
        }
        if (!participating) {
            if (assigned[i] != 0.0) {
                violations++;
                printf("property iter=%u skipped pile[%zu] assigned=%.12f\n", iter, i, assigned[i]);
            }
            continue;
        }
        if (!isfinite(assigned[i]) || assigned[i] < 0.0) {
            violations++;
            printf("property iter=%u assigned[%zu]=%.12f invalid\n", iter, i, assigned[i]);
        }
        if (assigned[i] > fmax(pile->rated_kw, pile->min_kw)) {
            violations++;
            printf("property iter=%u assigned[%zu]=%.12f above max(rated,min)\n", iter, i,
                   assigned[i]);
        }
        if (!(pile->need_kw > 0.0 && limit > 0.0 && total > 0.0)) {
            if (assigned[i] != pile->min_kw) {
                violations++;
                printf("property iter=%u idle pile[%zu] assigned=%.12f min=%.12f\n", iter, i,
                       assigned[i], pile->min_kw);
            }
            continue;
        }
        const double ratio = pile->need_kw / total;
        const double raw = limit * ratio;
        double expected;
        if (raw > pile->rated_kw) {
            expected = pile->rated_kw;
        } else if (raw < pile->min_kw) {
            expected = 0.0;
        } else {
            expected = raw;
        }
        if (!close_rel(assigned[i], expected)) {
            violations++;
            printf("property iter=%u branch pile[%zu] assigned=%.12f expected=%.12f\n", iter, i,
                   assigned[i], expected);
        }
    }
    return violations;
}

static void test_a8_property_10k(void **state) {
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
    printf("A8 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_ratio_and_rated_cap),
        cmocka_unit_test(test_a2_below_min_is_zero),
        cmocka_unit_test(test_a3_idle_gives_min),
        cmocka_unit_test(test_a4_rated_cap),
        cmocka_unit_test(test_a5_skips_invalid_and_offline),
        cmocka_unit_test(test_a6_strict_boundaries),
        cmocka_unit_test(test_a9_negative_need_raw_sum),
        cmocka_unit_test(test_a7_bad_config),
        cmocka_unit_test(test_a7_legal_edges),
        cmocka_unit_test(test_a8_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
