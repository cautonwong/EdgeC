/**
 * @file test_iems_ev_alloc_base.c
 * @brief P5-03c behavior tests for the pure base EV allocation refinement.
 *
 * Expected values are derived from the ticket five-column spec and v3
 * evhub_management.c:95-260, never from a run of the implementation.
 *
 * The earlier A5 line claimed limit=100 with two idle piles (min=7, need=50,
 * in=0) yields [7,7]; the ticket's own rules do not: steps 4-5 fill both
 * piles to 50, step 7 sees idle = 0 and sets both to 0 (v3:145-155,
 * 219-260). The revised A5 uses limit=24, where the min fill stops at 7 and
 * the idle pool is 10 > min, reproducing [7,7] and catching an idle
 * decrement; A5t pins the literal input and its spec-derived [0,0].
 *
 * Ticket A10 points at A2c, A2b, A3b, A4, A5 and A2 for the six mutations,
 * which this suite pins. The property oracle shares the spec reading with
 * the module, so it cannot alone prove five clauses: the sort is live,
 * max(timeA, timeB) is used, a failed minimum fill clears an old assigned,
 * the over-limit total includes offline_total, and the +0.01 tolerance is
 * live. A9a-A9e are hand vectors for those clauses, A9f pins the
 * idle-over-limit consequence, and a paired edit to the module and the
 * oracle leaves the property green but turns the matching hand vector red.
 * A10 pins the optional order_key (weight order wins, NULL keeps charge time,
 * equal keys keep the original index); A11 pins non-finite keys as
 * BAD_CONFIG.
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

#include "iems_ev_alloc_base.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000
#define TEST_MAX_PILES (IEMS_EV_BASE_MAX_PILES + 1)

typedef struct {
    double available;
    double budget_start;
    double idle_pool;
    unsigned min_filled;
    unsigned min_zeroed;
    unsigned need_filled;
    unsigned trim_min;
    unsigned paused;
    unsigned idle_hits;
} ref_stages_t;

typedef struct {
    double assigned[IEMS_EV_BASE_MAX_PILES];
    double remaining;
    uint32_t idle_count;
    ref_stages_t stages;
} ref_result_t;

static iems_ev_base_pile_t pile_make(bool valid, bool offline, double need, double rated,
                                     double min, double assigned, double real, int64_t time_a,
                                     int64_t time_b) {
    iems_ev_base_pile_t pile = {0};
    pile.valid = valid;
    pile.offline = offline;
    pile.need_kw = need;
    pile.rated_kw = rated;
    pile.min_kw = min;
    pile.assigned_kw = assigned;
    pile.real_power_kw = real;
    pile.charge_time_a_s = time_a;
    pile.charge_time_b_s = time_b;
    return pile;
}

static int64_t pile_max_time(const iems_ev_base_pile_t *pile) {
    return pile->charge_time_a_s > pile->charge_time_b_s ? pile->charge_time_a_s
                                                         : pile->charge_time_b_s;
}

static bool same_double(double a, double b) {
    return (isnan(a) && isnan(b)) || a == b;
}

/* Invariant 1: every field except assigned_kw must survive the call. */
static bool same_pile_except_assigned(const iems_ev_base_pile_t *a, const iems_ev_base_pile_t *b) {
    return a->valid == b->valid && a->offline == b->offline &&
           same_double(a->need_kw, b->need_kw) && same_double(a->rated_kw, b->rated_kw) &&
           same_double(a->min_kw, b->min_kw) && same_double(a->real_power_kw, b->real_power_kw) &&
           a->charge_time_a_s == b->charge_time_a_s && a->charge_time_b_s == b->charge_time_b_s;
}

static bool same_pile(const iems_ev_base_pile_t *a, const iems_ev_base_pile_t *b) {
    return same_pile_except_assigned(a, b) && same_double(a->assigned_kw, b->assigned_kw);
}

static void print_pile(const char *phase, size_t index, const iems_ev_base_pile_t *pile) {
    printf(
        "  %s pile[%zu] valid=%d offline=%d need=%.3f rated=%.3f min=%.3f assigned=%.3f "
        "real=%.3f timeA=%" PRId64 " timeB=%" PRId64 "\n",
        phase, index, (int)pile->valid, (int)pile->offline, pile->need_kw, pile->rated_kw,
        pile->min_kw, pile->assigned_kw, pile->real_power_kw, pile->charge_time_a_s,
        pile->charge_time_b_s);
}

static void print_stages(const ref_stages_t *stages) {
    printf(
        "  stages available=%.3f budget=%.3f idle_pool=%.3f min_filled=%u min_zeroed=%u "
        "need_filled=%u trim_min=%u paused=%u idle_hits=%u\n",
        stages->available, stages->budget_start, stages->idle_pool, stages->min_filled,
        stages->min_zeroed, stages->need_filled, stages->trim_min, stages->paused,
        stages->idle_hits);
}

/* Independent spec model: selection sort (the module uses insertion sort),
 * then the four stages written out separately from the module. */
static void reference_run(const iems_ev_base_pile_t *piles, size_t count, double limit,
                          double offline, ref_result_t *out) {
    double assigned[IEMS_EV_BASE_MAX_PILES];
    size_t order[IEMS_EV_BASE_MAX_PILES];
    ref_stages_t st = {0};

    for (size_t i = 0; i < count; i++) {
        assigned[i] = piles[i].assigned_kw;
        order[i] = i;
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

    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) sum += assigned[i];
    }
    st.available = limit - offline - sum;
    if (st.available < 0.0) st.available = 0.0;

    st.budget_start = st.available;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline && assigned[i] < piles[i].min_kw) {
            st.budget_start += assigned[i];
        }
    }
    double budget = st.budget_start;

    for (size_t k = 0; k < count; k++) {
        const size_t i = order[k];
        if (!piles[i].valid || piles[i].offline || !(assigned[i] < piles[i].min_kw)) continue;
        const double gap = piles[i].min_kw - assigned[i];
        if (budget >= gap) {
            budget -= gap;
            assigned[i] = piles[i].min_kw;
            st.min_filled++;
        } else {
            assigned[i] = 0.0;
            st.min_zeroed++;
        }
    }

    for (size_t k = 0; k < count && budget > 0.0; k++) {
        const size_t i = order[k];
        if (!piles[i].valid || piles[i].offline || !(assigned[i] < piles[i].need_kw)) continue;
        const double gap = piles[i].need_kw - assigned[i];
        if (budget >= gap) {
            budget -= gap;
            assigned[i] = piles[i].need_kw;
            st.need_filled++;
        }
    }

    double total = offline;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) total += assigned[i];
    }
    if (total > limit + 0.01) {
        size_t k = count;
        while (k > 0) {
            k--;
            const size_t i = order[k];
            if (piles[i].valid && !piles[i].offline) {
                if (assigned[i] > piles[i].min_kw) {
                    total -= assigned[i] - piles[i].min_kw;
                    assigned[i] = piles[i].min_kw;
                    st.trim_min++;
                }
                if (total <= limit) break;
            }
        }
        k = count;
        while (k > 0 && total > limit) {
            k--;
            const size_t i = order[k];
            if (piles[i].valid && !piles[i].offline) {
                if (assigned[i] > 0.0) {
                    total -= assigned[i];
                    assigned[i] = 0.0;
                    st.paused++;
                }
                if (total <= limit) break;
            }
        }
    }

    double total2 = offline;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid) total2 += assigned[i];
    }
    st.idle_pool = limit - total2;
    if (st.idle_pool < 0.0) st.idle_pool = 0.0;
    uint32_t idle_hits = 0;
    for (size_t k = 0; k < count; k++) {
        const size_t i = order[k];
        if (!piles[i].valid || piles[i].offline || piles[i].real_power_kw != 0.0) continue;
        idle_hits++;
        assigned[i] = st.idle_pool > piles[i].min_kw ? piles[i].min_kw : 0.0;
    }
    st.idle_hits = idle_hits;

    double remaining = limit - offline;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && !piles[i].offline) remaining -= assigned[i];
    }
    if (remaining < 0.0) remaining = 0.0;

    for (size_t i = 0; i < count; i++) out->assigned[i] = assigned[i];
    out->remaining = remaining;
    out->idle_count = idle_hits;
    out->stages = st;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

/* Direct io call with an explicit traversal key; no time-order reference. */
static iems_ev_base_status_t run_ordered(iems_ev_base_pile_t *piles, size_t count, double limit,
                                         const double *order_key, double *remaining,
                                         uint32_t *idle_count) {
    iems_ev_alloc_base_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.offline_total_kw = 0.0;
    io.remaining_kw = remaining;
    io.idle_count = idle_count;
    io.order_key = order_key;
    return iems_ev_alloc_base(&io);
}

static iems_ev_base_status_t run_case(const char *tag, iems_ev_base_pile_t *piles, size_t count,
                                      double limit, double offline, double *remaining,
                                      uint32_t *idle_count) {
    iems_ev_base_pile_t before[TEST_MAX_PILES];
    for (size_t i = 0; i < count; i++) before[i] = piles[i];

    ref_result_t ref = {0};
    reference_run(piles, count, limit, offline, &ref);
    printf("%s limit=%.3f offline=%.3f count=%zu\n", tag, limit, offline, count);
    for (size_t i = 0; i < count; i++) print_pile("in", i, &piles[i]);
    print_stages(&ref.stages);

    iems_ev_alloc_base_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.offline_total_kw = offline;
    io.remaining_kw = remaining;
    io.idle_count = idle_count;
    const iems_ev_base_status_t status = iems_ev_alloc_base(&io);

    printf("  status=%d\n", (int)status);
    for (size_t i = 0; i < count; i++) print_pile("out", i, &piles[i]);
    printf("  -> remaining=%.3f idle_count=%u\n", remaining != NULL ? *remaining : -1.0,
           idle_count != NULL ? *idle_count : 0u);
    for (size_t i = 0; i < count; i++) {
        if (!same_pile_except_assigned(&before[i], &piles[i])) {
            printf("MISMATCH %s pile[%zu] non-assigned field changed\n", tag, i);
        }
        assert_true(same_pile_except_assigned(&before[i], &piles[i]));
    }
    return status;
}

static void test_a1_min_fill_and_need_fill(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 50.0, 60.0, 10.0, 2.0, 1.0, 10, 0);
    piles[1] = pile_make(true, false, 40.0, 40.0, 5.0, 3.0, 1.0, 20, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A1", piles, 2, 100.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 50.0, "A1 pile0");
    assert_close_msg(piles[1].assigned_kw, 40.0, "A1 pile1");
    assert_close_msg(remaining, 10.0, "A1 remaining");
    assert_int_equal(idle_count, 0u);
}

static void test_a2_min_shortfall_then_need(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 10.0, 10.0, 6.0, 0.0, 1.0, 20, 0);
    piles[1] = pile_make(true, false, 10.0, 10.0, 6.0, 0.0, 1.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A2", piles, 2, 10.0, 0.0, &remaining, &idle_count), IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 10.0, "A2 pile0");
    assert_close_msg(piles[1].assigned_kw, 0.0, "A2 pile1 stays 0 after min shortfall");
    assert_close_msg(remaining, 0.0, "A2 remaining");
    assert_int_equal(idle_count, 0u);
}

/* Need fill walks the descending-time order: pile 0 (time 20) takes its gap
 * first, leaving 4, so pile 1's gap 8 cannot fit. Reversed order would give
 * [0, 8]. */
static void test_a2b_need_fill_follows_order(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 6.0, 6.0, 0.0, 0.0, 1.0, 20, 0);
    piles[1] = pile_make(true, false, 8.0, 8.0, 0.0, 0.0, 1.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A2b", piles, 2, 10.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 6.0, "A2b pile0 first in order");
    assert_close_msg(piles[1].assigned_kw, 0.0, "A2b pile1 gap does not fit");
    assert_close_msg(remaining, 4.0, "A2b remaining");
    assert_int_equal(idle_count, 0u);
}

/* Min-fill budget includes the old assigned of below-min piles: budget is
 * 11 + 3 = 14, so all three reach min 5; need fill then raises two to 6 and
 * the tail trim/pause leaves [5,5,0]. Dropping the old value from the budget
 * gives budget 11 and a different [6,6,0]. */
static void test_a2c_min_budget_keeps_old_assigned(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[3];
    piles[0] = pile_make(true, false, 6.0, 6.0, 5.0, 1.0, 1.0, 30, 0);
    piles[1] = pile_make(true, false, 6.0, 6.0, 5.0, 1.0, 1.0, 20, 0);
    piles[2] = pile_make(true, false, 6.0, 6.0, 5.0, 1.0, 1.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A2c", piles, 3, 14.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 5.0, "A2c pile0 trimmed to min");
    assert_close_msg(piles[1].assigned_kw, 5.0, "A2c pile1 trimmed to min");
    assert_close_msg(piles[2].assigned_kw, 0.0, "A2c pile2 paused");
    assert_close_msg(remaining, 4.0, "A2c remaining");
    assert_int_equal(idle_count, 0u);
}

static void test_a3_trim_to_min_from_tail(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 50.0, 50.0, 50.0, 50.0, 1.0, 20, 0);
    piles[1] = pile_make(true, false, 50.0, 50.0, 50.0, 60.0, 1.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A3", piles, 2, 100.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 50.0, "A3 pile0");
    assert_close_msg(piles[1].assigned_kw, 50.0, "A3 pile1 trimmed to min");
    assert_close_msg(remaining, 0.0, "A3 remaining");
    assert_int_equal(idle_count, 0u);
}

/* Only pile 0 is above min, so a head-first trim reduces it and stops at
 * [50,30]; the tail-first v3 loop reduces only pile 1 and stops at [90,10]. */
static void test_a3b_head_trim_would_differ(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 90.0, 90.0, 50.0, 90.0, 1.0, 20, 0);
    piles[1] = pile_make(true, false, 30.0, 30.0, 10.0, 30.0, 1.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A3b", piles, 2, 100.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 90.0, "A3b pile0 untouched");
    assert_close_msg(piles[1].assigned_kw, 10.0, "A3b pile1 trimmed to min");
    assert_close_msg(remaining, 0.0, "A3b remaining");
    assert_int_equal(idle_count, 0u);
}

static void test_a4_pause_shortest(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 6.0, 6.0, 6.0, 6.0, 1.0, 10, 0);
    piles[1] = pile_make(true, false, 6.0, 6.0, 6.0, 6.0, 1.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A4", piles, 2, 10.0, 0.0, &remaining, &idle_count), IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 6.0, "A4 pile0 kept");
    assert_close_msg(piles[1].assigned_kw, 0.0, "A4 pile1 paused");
    assert_close_msg(remaining, 4.0, "A4 remaining");
    assert_int_equal(idle_count, 0u);
}

/* Intended idle behavior: available 24 fills both piles to 7 (budget 10 left),
 * the need gaps do not fit, total is 14 and the idle pool is 10 > 7, so both
 * idle piles take min without decrementing the pool. A decrement gives
 * [7, 0]. */
static void test_a5_idle_no_decrement(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 50.0, 50.0, 7.0, 0.0, 0.0, 10, 0);
    piles[1] = pile_make(true, false, 50.0, 50.0, 7.0, 0.0, 0.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A5", piles, 2, 24.0, 0.0, &remaining, &idle_count), IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 7.0, "A5 pile0 idle min");
    assert_close_msg(piles[1].assigned_kw, 7.0, "A5 pile1 idle min, pool not decremented");
    assert_close_msg(remaining, 10.0, "A5 remaining");
    assert_int_equal(idle_count, 2u);
}

/* The ticket's literal A5 input under the ticket's own rules: available 100
 * fills min 7, the need gaps 43 fit and take both piles to 50, total is 100,
 * idle is 0, so step 7 sets both idle piles to 0. */
static void test_a5t_literal_ticket_inputs(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 50.0, 50.0, 7.0, 0.0, 0.0, 10, 0);
    piles[1] = pile_make(true, false, 50.0, 50.0, 7.0, 0.0, 0.0, 10, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A5t", piles, 2, 100.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 0.0, "A5t pile0 idle pool 0");
    assert_close_msg(piles[1].assigned_kw, 0.0, "A5t pile1 idle pool 0");
    assert_close_msg(remaining, 100.0, "A5t remaining after step 7 zeroes both");
    assert_int_equal(idle_count, 2u);
}

/* v3 uses a strict idle > min. With one pile at min 7 and idle pool 7 the
 * pile is set to 0, not 7. */
static void test_a5b_idle_strict_boundary(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[1];
    piles[0] = pile_make(true, false, 7.0, 7.0, 7.0, 0.0, 0.0, 0, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A5b", piles, 1, 14.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 0.0, "A5b idle == min does not assign");
    assert_close_msg(remaining, 14.0, "A5b remaining");
    assert_int_equal(idle_count, 1u);
}

/* Offline pile: its assigned is excluded from steps 3-6 but its valid offline
 * assigned enters step 7's total2, so the idle pool is 0 rather than 3. The
 * offline pile keeps assigned 5. */
static void test_a6_offline_sums(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[4];
    piles[0] = pile_make(true, true, 5.0, 5.0, 1.0, 5.0, 0.0, 30, 0);
    piles[1] = pile_make(true, false, 40.0, 40.0, 5.0, 30.0, 5.0, 20, 0);
    piles[2] = pile_make(true, false, 40.0, 40.0, 5.0, 10.0, 5.0, 10, 0);
    piles[3] = pile_make(true, false, 0.0, 0.0, 1.0, 0.0, 0.0, 5, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A6", piles, 4, 64.0, 20.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 5.0, "A6 offline pile untouched");
    assert_close_msg(piles[1].assigned_kw, 30.0, "A6 pile1");
    assert_close_msg(piles[2].assigned_kw, 10.0, "A6 pile2");
    assert_close_msg(piles[3].assigned_kw, 0.0, "A6 idle pile gets 0 because offline total2");
    assert_close_msg(remaining, 4.0, "A6 remaining");
    assert_int_equal(idle_count, 1u);
}

static void test_a7_bounds_and_last_pile(void **state) {
    (void)state;
    iems_ev_base_pile_t piles30[30];
    for (size_t i = 0; i < 29; i++) {
        piles30[i] = pile_make(true, false, 0.0, 0.0, 0.0, 0.0, 1.0, 0, 0);
    }
    piles30[29] = pile_make(true, false, 5.0, 5.0, 0.0, 5.0, 0.0, 0, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A7 last pile", piles30, 30, 10.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles30[29].assigned_kw, 0.0, "A7 last pile reached by the idle loop");
    assert_close_msg(remaining, 10.0, "A7 remaining");
    assert_int_equal(idle_count, 1u);

    iems_ev_base_pile_t piles31[31];
    for (size_t i = 0; i < 30; i++) {
        piles31[i] = pile_make(true, false, 0.0, 0.0, 0.0, 0.0, 1.0, 0, 0);
    }
    piles31[30] = pile_make(true, false, 5.0, 5.0, 0.0, 5.0, 0.0, 0, 0);
    remaining = -1.0;
    idle_count = 99;
    iems_ev_alloc_base_io_t io = {0};
    io.piles = piles31;
    io.count = 31;
    io.limit_kw = 10.0;
    io.offline_total_kw = 0.0;
    io.remaining_kw = &remaining;
    io.idle_count = &idle_count;
    printf("A7 MAX=%d count=31\n", IEMS_EV_BASE_MAX_PILES);
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_OK);
    assert_close_msg(piles31[30].assigned_kw, 0.0, "A7 count31 last pile idle");
    assert_close_msg(remaining, 10.0, "A7 count31 remaining");
    assert_int_equal(idle_count, 1u);

    iems_ev_base_pile_t over[TEST_MAX_PILES];
    for (size_t i = 0; i < TEST_MAX_PILES; i++) {
        over[i] = pile_make(true, false, 10.0, 10.0, 1.0, 7.0, 1.0, 0, 0);
    }
    remaining = -1.0;
    idle_count = 99;
    io = (iems_ev_alloc_base_io_t){0};
    io.piles = over;
    io.count = TEST_MAX_PILES;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.remaining_kw = &remaining;
    io.idle_count = &idle_count;
    printf("A7 count=%d over the cap\n", TEST_MAX_PILES);
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_BAD_CONFIG);
    for (size_t i = 0; i < TEST_MAX_PILES; i++) {
        assert_close_msg(over[i].assigned_kw, 7.0, "A7 over-cap pile untouched");
    }
    assert_close_msg(remaining, 0.0, "A7 over-cap remaining");
    assert_int_equal(idle_count, 0u);

    iems_ev_base_pile_t dummy = pile_make(true, false, 0.0, 0.0, 0.0, 0.0, 1.0, 0, 0);
    io.piles = &dummy;
    io.count = 0;
    io.limit_kw = 50.0;
    io.offline_total_kw = 10.0;
    remaining = -1.0;
    idle_count = 99;
    printf("A7 count=0\n");
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_OK);
    assert_close_msg(remaining, 40.0, "A7 count0 remaining");
    assert_int_equal(idle_count, 0u);
    io.limit_kw = 10.0;
    io.offline_total_kw = 50.0;
    remaining = -1.0;
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_OK);
    assert_close_msg(remaining, 0.0, "A7 count0 clamped remaining");
}

static void expect_bad(const char *tag, iems_ev_base_pile_t *piles, size_t count, double limit,
                       double offline) {
    iems_ev_base_pile_t before[TEST_MAX_PILES];
    for (size_t i = 0; i < count; i++) before[i] = piles[i];
    double remaining = -1.0;
    uint32_t idle_count = 99;
    iems_ev_alloc_base_io_t io = {0};
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit;
    io.offline_total_kw = offline;
    io.remaining_kw = &remaining;
    io.idle_count = &idle_count;

    printf("A8 %s\n", tag);
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_BAD_CONFIG);
    assert_close_msg(remaining, 0.0, tag);
    assert_int_equal(idle_count, 0u);
    for (size_t i = 0; i < count; i++) {
        if (!same_pile(&before[i], &piles[i])) printf("MISMATCH %s pile[%zu] changed\n", tag, i);
        assert_true(same_pile(&before[i], &piles[i]));
    }
}

static void test_a8_bad_config(void **state) {
    (void)state;
    printf("A8 NULL io\n");
    assert_int_equal(iems_ev_alloc_base(NULL), IEMS_EV_BASE_BAD_CONFIG);

    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 10.0, 10.0, 1.0, 2.0, 1.0, 10, 0);
    piles[1] = pile_make(true, false, 10.0, 10.0, 1.0, 2.0, 1.0, 20, 0);

    printf("A8 NULL piles\n");
    double remaining = -1.0;
    uint32_t idle_count = 99;
    iems_ev_alloc_base_io_t io = {0};
    io.piles = NULL;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.remaining_kw = &remaining;
    io.idle_count = &idle_count;
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_BAD_CONFIG);
    assert_close_msg(remaining, 0.0, "A8 NULL piles remaining");
    assert_int_equal(idle_count, 0u);

    expect_bad("NaN limit", piles, 2, NAN, 0.0);
    expect_bad("infinite limit", piles, 2, INFINITY, 0.0);
    expect_bad("negative limit", piles, 2, -1.0, 0.0);
    expect_bad("NaN offline total", piles, 2, 100.0, NAN);
    expect_bad("infinite offline total", piles, 2, 100.0, INFINITY);
    expect_bad("negative offline total", piles, 2, 100.0, -1.0);

    piles[0].need_kw = NAN;
    expect_bad("NaN need", piles, 2, 100.0, 0.0);
    piles[0].need_kw = INFINITY;
    expect_bad("infinite need", piles, 2, 100.0, 0.0);
    piles[0].need_kw = 10.0;

    piles[0].rated_kw = NAN;
    expect_bad("NaN rated", piles, 2, 100.0, 0.0);
    piles[0].rated_kw = -1.0;
    expect_bad("negative rated", piles, 2, 100.0, 0.0);
    piles[0].rated_kw = 10.0;

    piles[0].min_kw = NAN;
    expect_bad("NaN min", piles, 2, 100.0, 0.0);
    piles[0].min_kw = -1.0;
    expect_bad("negative min", piles, 2, 100.0, 0.0);
    piles[0].min_kw = 1.0;

    piles[0].assigned_kw = NAN;
    expect_bad("NaN assigned", piles, 2, 100.0, 0.0);
    piles[0].assigned_kw = -1.0;
    expect_bad("negative assigned", piles, 2, 100.0, 0.0);
    piles[0].assigned_kw = 2.0;

    piles[0].real_power_kw = NAN;
    expect_bad("NaN real power", piles, 2, 100.0, 0.0);
    piles[0].real_power_kw = -1.0;
    expect_bad("negative real power", piles, 2, 100.0, 0.0);
    piles[0].real_power_kw = 1.0;

    piles[1].valid = false;
    piles[1].assigned_kw = -1.0;
    expect_bad("negative assigned on invalid pile", piles, 2, 100.0, 0.0);
    piles[1].valid = true;
    piles[1].assigned_kw = 2.0;

    piles[1].offline = true;
    piles[1].real_power_kw = -1.0;
    expect_bad("negative real on offline pile", piles, 2, 100.0, 0.0);
    piles[1].offline = false;
    piles[1].real_power_kw = 1.0;
}

static void test_a8_legal_edges(void **state) {
    (void)state;
    iems_ev_base_pile_t dummy = pile_make(true, false, 0.0, 0.0, 0.0, 0.0, 1.0, 0, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;
    iems_ev_alloc_base_io_t io = {0};
    io.piles = &dummy;
    io.count = 0;
    io.limit_kw = 50.0;
    io.offline_total_kw = 10.0;
    io.remaining_kw = &remaining;
    io.idle_count = &idle_count;

    printf("A8 count=0 is OK\n");
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_OK);
    assert_close_msg(remaining, 40.0, "A8 count0 remaining");
    assert_int_equal(idle_count, 0u);

    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 50.0, 60.0, 10.0, 2.0, 1.0, 10, 0);
    piles[1] = pile_make(true, false, 40.0, 40.0, 5.0, 3.0, 1.0, 20, 0);
    io.piles = piles;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.remaining_kw = NULL;
    io.idle_count = NULL;

    printf("A8 NULL output pointers are OK\n");
    assert_int_equal(iems_ev_alloc_base(&io), IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 50.0, "A8 NULL outs pile0");
    assert_close_msg(piles[1].assigned_kw, 40.0, "A8 NULL outs pile1");

    iems_ev_base_pile_t negative_need = pile_make(true, false, -5.0, 0.0, 0.0, 0.0, 1.0, 0, 0);
    remaining = -1.0;
    idle_count = 99;
    assert_int_equal(run_case("A8 negative need is legal", &negative_need, 1, 10.0, 0.0, &remaining,
                              &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(negative_need.assigned_kw, 0.0, "A8 negative need assigns nothing");
    assert_close_msg(remaining, 10.0, "A8 negative need remaining");
    assert_int_equal(idle_count, 0u);
}

/* A9a: the walk uses the descending-time order, not the input order. Times
 * 10/20/30 reverse the array, so the input-order answer [6,0,0] differs from
 * the sorted answer [0,0,6]. */
static void test_a9a_sort_effective(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[3];
    piles[0] = pile_make(true, false, 6.0, 6.0, 6.0, 0.0, 1.0, 10, 0);
    piles[1] = pile_make(true, false, 6.0, 6.0, 6.0, 0.0, 1.0, 20, 0);
    piles[2] = pile_make(true, false, 6.0, 6.0, 6.0, 0.0, 1.0, 30, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A9a", piles, 3, 10.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 0.0, "A9a pile0 not first");
    assert_close_msg(piles[1].assigned_kw, 0.0, "A9a pile1 not first");
    assert_close_msg(piles[2].assigned_kw, 6.0, "A9a pile2 longest time wins");
    assert_close_msg(remaining, 4.0, "A9a remaining");
    assert_int_equal(idle_count, 0u);
}

/* A9b: the key is max(timeA, timeB). Pile 0 has the longer B time and must
 * lead; a timeA-only key would pick pile 1 and give [0,6]. */
static void test_a9b_max_of_charge_times(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 6.0, 6.0, 6.0, 0.0, 1.0, 10, 50);
    piles[1] = pile_make(true, false, 6.0, 6.0, 6.0, 0.0, 1.0, 20, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A9b", piles, 2, 10.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 6.0, "A9b pile0 leads on max time");
    assert_close_msg(piles[1].assigned_kw, 0.0, "A9b pile1 gap does not fit");
    assert_close_msg(remaining, 4.0, "A9b remaining");
    assert_int_equal(idle_count, 0u);
}

/* A9c: a failed minimum fill clears the old assigned (> 0). Budget 3 is
 * below the 4 kW gap, so the pile becomes 0; a shared edit that keeps the old
 * 2 stays [2] with remaining 1. */
static void test_a9c_min_failure_clears_old(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[1];
    piles[0] = pile_make(true, false, 6.0, 6.0, 6.0, 2.0, 1.0, 0, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A9c", piles, 1, 3.0, 0.0, &remaining, &idle_count), IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 0.0, "A9c failed min fill clears the old 2");
    assert_close_msg(remaining, 3.0, "A9c remaining");
    assert_int_equal(idle_count, 0u);
}

/* A9d: the over-limit total includes offline_total. Total 12 > 10.01 trims
 * the 6 kW pile to 0; dropping the offline term keeps 6. */
static void test_a9d_total_includes_offline(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[1];
    piles[0] = pile_make(true, false, 6.0, 6.0, 0.0, 6.0, 1.0, 0, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A9d", piles, 1, 10.0, 6.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 0.0, "A9d offline total forces the trim");
    assert_close_msg(remaining, 4.0, "A9d remaining");
    assert_int_equal(idle_count, 0u);
}

/* A9e: the trim threshold is limit + 0.01. A 10.005 total stays; dropping
 * the tolerance trims it to 0. */
static void test_a9e_tolerance_threshold(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[1];
    piles[0] = pile_make(true, false, 10.005, 10.005, 0.0, 10.005, 1.0, 0, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A9e", piles, 1, 10.0, 0.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 10.005, "A9e within the +0.01 tolerance");
    assert_close_msg(remaining, 0.0, "A9e remaining");
    assert_int_equal(idle_count, 0u);
}

/* A9f: the idle step does not decrement its pool, so idle power can push
 * offline + online over the limit. offline 4, idle pool 6; the three paused
 * piles have min 7, 4 and 3, so step 7 writes 0, 4 and 3 and the final total
 * is 11 > limit 10. */
static void test_a9f_idle_over_limit(void **state) {
    (void)state;
    iems_ev_base_pile_t piles[3];
    piles[0] = pile_make(true, false, 7.0, 7.0, 7.0, 7.0, 0.0, 40, 0);
    piles[1] = pile_make(true, false, 4.0, 4.0, 4.0, 4.0, 0.0, 30, 0);
    piles[2] = pile_make(true, false, 3.0, 3.0, 3.0, 3.0, 0.0, 20, 0);
    double remaining = -1.0;
    uint32_t idle_count = 99;

    assert_int_equal(run_case("A9f", piles, 3, 10.0, 4.0, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(piles[0].assigned_kw, 0.0, "A9f pile0 min above idle pool");
    assert_close_msg(piles[1].assigned_kw, 4.0, "A9f pile1 idle min");
    assert_close_msg(piles[2].assigned_kw, 3.0, "A9f pile2 idle min, pool not shared");
    assert_close_msg(remaining, 0.0, "A9f remaining");
    assert_int_equal(idle_count, 3u);
}

/* A10: a non-NULL order_key replaces the charge-time order at every stage.
 * AVG audit vector (v3:475): weights 8.844697/4.005303, first pass
 * 4.129820/1.870180, min 5 each, limit 6. Weight order pauses pile 1 -> [5,0],
 * remaining 1; the same piles with order_key NULL follow charge time (pile 1
 * is 30 s) and pause pile 0 -> [0,5]. Equal keys fall back to the original
 * index, so a one-unit min budget reaches pile 0 first even though pile 1 has
 * the longer charge time. */
static void test_a10_order_key_overrides_time(void **state) {
    (void)state;
    const double weight_key[2] = {8.844696969696969, 4.005303030303031};
    const double first_pass[2] = {4.129819596745667, 1.8701804032543334};

    iems_ev_base_pile_t weighted[2];
    weighted[0] = pile_make(true, false, 50.0, 50.0, 5.0, first_pass[0], 10.0, 10, 10);
    weighted[1] = pile_make(true, false, 5.0, 10.0, 5.0, first_pass[1], 10.0, 30, 30);
    double remaining = -1.0;
    uint32_t idle_count = 99;
    printf("A10 weight order\n");
    assert_int_equal(run_ordered(weighted, 2, 6.0, weight_key, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(weighted[0].assigned_kw, 5.0, "A10 weight order keeps pile0");
    assert_close_msg(weighted[1].assigned_kw, 0.0, "A10 weight order pauses pile1");
    assert_close_msg(remaining, 1.0, "A10 weight order remaining");
    assert_int_equal(idle_count, 0u);

    iems_ev_base_pile_t by_time[2];
    by_time[0] = pile_make(true, false, 50.0, 50.0, 5.0, first_pass[0], 10.0, 10, 10);
    by_time[1] = pile_make(true, false, 5.0, 10.0, 5.0, first_pass[1], 10.0, 30, 30);
    remaining = -1.0;
    idle_count = 99;
    printf("A10 NULL order key keeps charge time\n");
    assert_int_equal(run_ordered(by_time, 2, 6.0, NULL, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(by_time[0].assigned_kw, 0.0, "A10 time order pauses pile0");
    assert_close_msg(by_time[1].assigned_kw, 5.0, "A10 time order keeps pile1");
    assert_close_msg(remaining, 1.0, "A10 time order remaining");
    assert_int_equal(idle_count, 0u);

    const double tie_key[2] = {5.0, 5.0};
    iems_ev_base_pile_t tied[2];
    tied[0] = pile_make(true, false, 10.0, 10.0, 1.0, 0.0, 10.0, 10, 0);
    tied[1] = pile_make(true, false, 10.0, 10.0, 1.0, 0.0, 10.0, 30, 0);
    remaining = -1.0;
    idle_count = 99;
    printf("A10 equal keys keep original index\n");
    assert_int_equal(run_ordered(tied, 2, 1.0, tie_key, &remaining, &idle_count),
                     IEMS_EV_BASE_OK);
    assert_close_msg(tied[0].assigned_kw, 1.0, "A10 tie takes pile0 min");
    assert_close_msg(tied[1].assigned_kw, 0.0, "A10 tie leaves pile1");
    assert_close_msg(remaining, 0.0, "A10 tie remaining");
    assert_int_equal(idle_count, 0u);
}

/* A11: any non-finite order key is BAD_CONFIG with outputs zeroed and the
 * piles untouched. */
static void expect_bad_key(const char *tag, const double *order_key) {
    iems_ev_base_pile_t piles[2];
    piles[0] = pile_make(true, false, 10.0, 10.0, 1.0, 2.0, 1.0, 10, 0);
    piles[1] = pile_make(true, false, 10.0, 10.0, 1.0, 2.0, 1.0, 20, 0);
    iems_ev_base_pile_t before[2] = {piles[0], piles[1]};
    double remaining = -1.0;
    uint32_t idle_count = 99;
    printf("A11 %s\n", tag);
    assert_int_equal(run_ordered(piles, 2, 100.0, order_key, &remaining, &idle_count),
                     IEMS_EV_BASE_BAD_CONFIG);
    assert_close_msg(remaining, 0.0, tag);
    assert_int_equal(idle_count, 0u);
    for (size_t i = 0; i < 2; i++) {
        assert_true(same_pile(&before[i], &piles[i]));
    }
}

static void test_a11_order_key_bad(void **state) {
    (void)state;
    const double nan_key[2] = {5.0, NAN};
    const double inf_key[2] = {INFINITY, 1.0};
    expect_bad_key("NaN order key", nan_key);
    expect_bad_key("infinite order key", inf_key);
}

/* ---------------------------------------------------------------- A9 */

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ULL;
}

static double random_kw(void) {
    return (double)(rng_next() % 2000001ULL) / 1000.0;
}

static double pick_from(const double *values, size_t count) {
    return values[rng_next() % count];
}

static void generate_case(unsigned iter, iems_ev_base_pile_t piles[IEMS_EV_BASE_MAX_PILES],
                          size_t *count, double *limit_kw, double *offline_kw) {
    static const double kNeed[] = {-6.0, -1.0, 0.0,  1e-9, 0.001, 0.5,  1.0,  2.0,   5.0,
                                   6.0,  7.0,  10.0, 30.0, 50.0,  60.0, 80.0, 100.0, 1000.0};
    static const double kNonNeg[] = {0.0, 1e-9, 0.001, 0.5,  1.0,  2.0,  5.0,   6.0,
                                     7.0, 10.0, 30.0,  50.0, 60.0, 80.0, 100.0, 1000.0};
    static const int64_t kTimes[] = {-5, -1, 0, 1, 5, 10, 20, 60, 100, 3600};
    const size_t time_count = sizeof(kTimes) / sizeof(kTimes[0]);

    size_t n;
    if (iter % 1000u == 0u) {
        n = IEMS_EV_BASE_MAX_PILES;
    } else if (iter % 997u == 0u) {
        n = 1;
    } else if (iter % 991u == 0u) {
        n = 0;
    } else {
        n = (size_t)(rng_next() % (IEMS_EV_BASE_MAX_PILES + 1u));
    }
    *count = n;

    for (size_t i = 0; i < n; i++) {
        const bool valid = (rng_next() & 1u) != 0u;
        const bool offline = (rng_next() % 4u) == 0u;
        const double need = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNeed, 18);
        const double rated = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNonNeg, 16);
        const double min = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNonNeg, 16);
        const double assigned = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNonNeg, 16);
        double real;
        if ((rng_next() % 3u) == 0u) {
            real = 0.0;
        } else if ((rng_next() & 1u) != 0u) {
            real = random_kw();
        } else {
            real = pick_from(kNonNeg, 16);
        }
        const int64_t time_b = kTimes[rng_next() % time_count];
        const int64_t time_a = (rng_next() % 2u) == 0u ? time_b : kTimes[rng_next() % time_count];
        piles[i] = pile_make(valid, offline, need, rated, min, assigned, real, time_a, time_b);
    }

    *limit_kw = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNonNeg, 16);
    *offline_kw = (rng_next() % 3u) == 0u ? random_kw() : pick_from(kNonNeg, 16);
}

static int property_case(unsigned iter) {
    iems_ev_base_pile_t piles[IEMS_EV_BASE_MAX_PILES];
    iems_ev_base_pile_t original[IEMS_EV_BASE_MAX_PILES];
    iems_ev_base_pile_t run1[IEMS_EV_BASE_MAX_PILES];
    iems_ev_base_pile_t run2[IEMS_EV_BASE_MAX_PILES];
    size_t count = 0;
    double limit_kw = 0.0;
    double offline_kw = 0.0;
    int violations = 0;
    int reported = 0;

    generate_case(iter, piles, &count, &limit_kw, &offline_kw);
    for (size_t i = 0; i < count; i++) {
        original[i] = piles[i];
        run1[i] = piles[i];
        run2[i] = piles[i];
    }

    ref_result_t ref = {0};
    reference_run(piles, count, limit_kw, offline_kw, &ref);

    double remain1 = -1.0;
    double remain2 = -1.0;
    uint32_t idle1 = 999;
    uint32_t idle2 = 999;
    iems_ev_alloc_base_io_t io = {0};
    io.count = count;
    io.limit_kw = limit_kw;
    io.offline_total_kw = offline_kw;

    io.piles = run1;
    io.remaining_kw = &remain1;
    io.idle_count = &idle1;
    const iems_ev_base_status_t status1 = iems_ev_alloc_base(&io);
    io.piles = run2;
    io.remaining_kw = &remain2;
    io.idle_count = &idle2;
    const iems_ev_base_status_t status2 = iems_ev_alloc_base(&io);

    if (status1 != IEMS_EV_BASE_OK || status2 != IEMS_EV_BASE_OK) {
        violations++;
        if (reported++ < 3)
            printf("property iter=%u status=%d/%d\n", iter, (int)status1, (int)status2);
    }
    if (remain1 != remain2 || idle1 != idle2) {
        violations++;
        if (reported++ < 3) {
            printf("property iter=%u not deterministic remaining=%.12f/%.12f idle=%u/%u\n", iter,
                   remain1, remain2, idle1, idle2);
        }
    }
    if (remain1 < 0.0) {
        violations++;
        if (reported++ < 3) printf("property iter=%u remaining=%.12f negative\n", iter, remain1);
    }
    if ((size_t)idle1 > count) {
        violations++;
        if (reported++ < 3)
            printf("property iter=%u idle_count=%u > count=%zu\n", iter, idle1, count);
    }
    if (fabs(remain1 - ref.remaining) > EPS) {
        violations++;
        if (reported++ < 3) {
            printf("property iter=%u remaining=%.12f reference=%.12f\n", iter, remain1,
                   ref.remaining);
        }
    }
    if (idle1 != ref.idle_count) {
        violations++;
        if (reported++ < 3) {
            printf("property iter=%u idle_count=%u reference=%u\n", iter, idle1, ref.idle_count);
        }
    }

    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        const iems_ev_base_pile_t *pile = &run1[i];
        if (!same_pile_except_assigned(&original[i], pile)) {
            violations++;
            if (reported++ < 3)
                printf("property iter=%u pile[%zu] non-assigned field changed\n", iter, i);
        }
        if ((!original[i].valid || original[i].offline) &&
            !same_double(pile->assigned_kw, original[i].assigned_kw)) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] skipped pile assigned %.12f -> %.12f\n", iter, i,
                       original[i].assigned_kw, pile->assigned_kw);
            }
        }
        if (!isfinite(pile->assigned_kw)) {
            violations++;
            if (reported++ < 3) printf("property iter=%u pile[%zu] non-finite assigned\n", iter, i);
        }
        if (pile->assigned_kw < 0.0) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] assigned=%.12f negative\n", iter, i,
                       pile->assigned_kw);
            }
        }
        if (fabs(pile->assigned_kw - ref.assigned[i]) > EPS) {
            violations++;
            if (reported++ < 3) {
                printf("property iter=%u pile[%zu] assigned=%.12f reference=%.12f\n", iter, i,
                       pile->assigned_kw, ref.assigned[i]);
            }
        }
        if (pile->valid && !pile->offline) sum += pile->assigned_kw;
    }

    double expect_remaining = limit_kw - offline_kw - sum;
    if (expect_remaining < 0.0) expect_remaining = 0.0;
    if (fabs(remain1 - expect_remaining) > EPS) {
        violations++;
        if (reported++ < 3) {
            printf("property iter=%u remaining=%.12f formula=%.12f\n", iter, remain1,
                   expect_remaining);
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
        cmocka_unit_test(test_a1_min_fill_and_need_fill),
        cmocka_unit_test(test_a2_min_shortfall_then_need),
        cmocka_unit_test(test_a2b_need_fill_follows_order),
        cmocka_unit_test(test_a2c_min_budget_keeps_old_assigned),
        cmocka_unit_test(test_a3_trim_to_min_from_tail),
        cmocka_unit_test(test_a3b_head_trim_would_differ),
        cmocka_unit_test(test_a4_pause_shortest),
        cmocka_unit_test(test_a5_idle_no_decrement),
        cmocka_unit_test(test_a5t_literal_ticket_inputs),
        cmocka_unit_test(test_a5b_idle_strict_boundary),
        cmocka_unit_test(test_a6_offline_sums),
        cmocka_unit_test(test_a7_bounds_and_last_pile),
        cmocka_unit_test(test_a8_bad_config),
        cmocka_unit_test(test_a8_legal_edges),
        cmocka_unit_test(test_a9a_sort_effective),
        cmocka_unit_test(test_a9b_max_of_charge_times),
        cmocka_unit_test(test_a9c_min_failure_clears_old),
        cmocka_unit_test(test_a9d_total_includes_offline),
        cmocka_unit_test(test_a9e_tolerance_threshold),
        cmocka_unit_test(test_a9f_idle_over_limit),
        cmocka_unit_test(test_a10_order_key_overrides_time),
        cmocka_unit_test(test_a11_order_key_bad),
        cmocka_unit_test(test_a9_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
