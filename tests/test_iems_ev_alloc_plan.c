/**
 * @file test_iems_ev_alloc_plan.c
 * @brief P5-03c behavior tests for the pure EV allocation pipeline.
 *
 * Expected values are derived from the ticket five-column spec and v3
 * evhub_management.c:789-833, never from a run of the implementation:
 *   A1: FCFS caps both piles at rated 5 -> first pass [5,5], remain 95. Base:
 *       available = 100 - 10 = 90; min fill does nothing (5 >= 2); need fill
 *       tops both to 10 -> [10,10]; remaining 80; idle 0.
 *   A2: avg A1 vector (times 10/0 and 30/0), w0 = 4.158333, w1 = 8.066667,
 *       total 12.225; shares 34.01/65.99 cap at need -> first pass [10,30],
 *       remain 60. Base leaves assigned because assigned == need -> [10,30],
 *       remaining 60, idle 0, no_weight false.
 *   A3: FOLLOW_NEED, limit 100, total_need 100: pile 0 need 1/min 5 gets
 *       share 1 (< min) -> 0; pile 1 need 99 gets 99. Base must not run; if
 *       it did, the need fill would raise pile 0 from 0 to 1. Expected
 *       [0, 99], remaining 1, idle 0.
 *   A4: FOLLOW_NEED, need 0 -> idle branch min 5. Base must not run, so
 *       idle_count stays 0 (base would report 1); remaining = 100 - 20 - 5.
 *   A5: one table, limit 60, both need 100 / rated 200 / min 1 / real 5,
 *       times 10 and 20. FCFS: pile 1 takes all 60 -> [0,60]. AVG: total
 *       weight 11.6, shares 28.706897/31.293103. FOLLOW_NEED: 30/30.
 *       Base leaves all three unchanged because available is 0 and no pile
 *       is below min.
 *   A6: each validation trigger is BAD_CONFIG with outputs zeroed for
 *       min(count, IEMS_EV_MAX_PILES) entries and the pile array untouched. A finite negative
 *       need is not a trigger; A8b pins its clamp-to-0 behavior.
 *   A7: 10k generated groups against the direct sub-module composition (same
 *       strategy order, AVG weights passed to base) plus the spec invariants;
 *       0 counterexamples.
 *   A8: the AVG audit vector proves the weight order reaches base ([5,0]) and
 *       FCFS keeps charge time ([0,5]).
 *   A9 (ticket EV-fix-2 A1): AVG no_weight, one online pile real 0, need 10,
 *       min 5, rated 10, limit 100. Base must not run: assigned 0, remaining
 *       100, idle 0, no_weight true (v3's NaN path also lands on 0).
 *   A10 (ticket EV-fix-2 A2): FOLLOW_NEED raw total: A need 50, B need -20,
 *       rated 200, min 1, limit 100. total_need 30; A 100*50/30 = 166.666667,
 *       B idle branch 1; remaining clamps to 0.
 *   A11 (ticket EV-fix-2 A3): AVG negative need clamp record: A need 100,
 *       B need -40, rated 200, min 1, real 10, times 10, limit 60. Weights
 *       7.8/2.55; A 60*7.8/10.35 = 45.217391; base min fill B to 1; remaining
 *       13.782609; no_weight false. v3 feeds the raw -40 into total_need, the
 *       weights and base's need fill, so its numbers differ; this pins the
 *       recorded clamp deviation, not v3 parity.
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
#include "iems_ev_alloc_base.h"
#include "iems_ev_alloc_fcfs.h"
#include "iems_ev_alloc_follow_need.h"
#include "iems_ev_alloc_plan.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000
#define PLAN_MAX IEMS_EV_PLAN_MAX_PILES

static iems_ev_plan_pile_t pile_make(bool valid, bool offline, double need, double rated,
                                     double min, double real, int64_t time_a, int64_t time_b) {
    iems_ev_plan_pile_t pile = {0};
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

static const char *strategy_name(iems_ev_plan_strategy_t strategy) {
    switch (strategy) {
        case IEMS_EV_PLAN_FCFS:
            return "FCFS";
        case IEMS_EV_PLAN_AVG:
            return "AVG";
        case IEMS_EV_PLAN_FOLLOW_NEED:
            return "FOLLOW_NEED";
    }
    return "INVALID";
}

/* The plan clamps demand for FCFS/AVG/base and keeps it raw for FOLLOW_NEED;
 * the oracle maps the same way so both sides share one stated contract. */
static double clamp_need(double need) {
    return need > 0.0 ? need : 0.0;
}

static void map_fcfs(const iems_ev_plan_io_t *io, iems_ev_pile_t *out) {
    for (size_t i = 0; i < io->count; i++) {
        out[i].valid = io->piles[i].valid;
        out[i].offline = io->piles[i].offline;
        out[i].need_kw = clamp_need(io->piles[i].need_kw);
        out[i].rated_kw = io->piles[i].rated_kw;
        out[i].min_kw = io->piles[i].min_kw;
        out[i].charge_time_a_s = io->piles[i].charge_time_a_s;
        out[i].charge_time_b_s = io->piles[i].charge_time_b_s;
    }
}

static void map_avg(const iems_ev_plan_io_t *io, iems_ev_avg_pile_t *out) {
    for (size_t i = 0; i < io->count; i++) {
        out[i].valid = io->piles[i].valid;
        out[i].offline = io->piles[i].offline;
        out[i].need_kw = clamp_need(io->piles[i].need_kw);
        out[i].rated_kw = io->piles[i].rated_kw;
        out[i].min_kw = io->piles[i].min_kw;
        out[i].real_power_kw = io->piles[i].real_power_kw;
        out[i].charge_time_a_s = io->piles[i].charge_time_a_s;
        out[i].charge_time_b_s = io->piles[i].charge_time_b_s;
    }
}

static void map_need(const iems_ev_plan_io_t *io, iems_ev_need_pile_t *out) {
    for (size_t i = 0; i < io->count; i++) {
        out[i].valid = io->piles[i].valid;
        out[i].offline = io->piles[i].offline;
        out[i].need_kw = io->piles[i].need_kw;
        out[i].rated_kw = io->piles[i].rated_kw;
        out[i].min_kw = io->piles[i].min_kw;
    }
}

/* The strategy's first module alone; used for the A1-A5 log line and by the
 * direct-composition property oracle. weight_out receives the AVG weights so
 * the oracle can pass them to base as the order key. */
static iems_ev_plan_status_t direct_first_pass(const iems_ev_plan_io_t *io, double *assigned,
                                               bool *no_weight, double *weight_out) {
    *no_weight = false;
    switch (io->strategy) {
        case IEMS_EV_PLAN_FCFS: {
            iems_ev_pile_t piles[PLAN_MAX];
            map_fcfs(io, piles);
            iems_ev_alloc_input_t in = {0};
            in.piles = piles;
            in.count = io->count;
            in.limit_kw = io->limit_kw;
            in.offline_total_kw = io->offline_total_kw;
            in.assigned_kw = assigned;
            return iems_ev_alloc_fcfs(&in) == IEMS_EV_ALLOC_OK ? IEMS_EV_PLAN_OK
                                                               : IEMS_EV_PLAN_BAD_CONFIG;
        }
        case IEMS_EV_PLAN_AVG: {
            iems_ev_avg_pile_t piles[PLAN_MAX];
            map_avg(io, piles);
            iems_ev_alloc_avg_io_t avg_io = {0};
            avg_io.piles = piles;
            avg_io.count = io->count;
            avg_io.limit_kw = io->limit_kw;
            avg_io.offline_total_kw = io->offline_total_kw;
            avg_io.weight = weight_out;
            avg_io.assigned_kw = assigned;
            avg_io.no_weight = no_weight;
            return iems_ev_alloc_avg(&avg_io) == IEMS_EV_AVG_OK ? IEMS_EV_PLAN_OK
                                                                : IEMS_EV_PLAN_BAD_CONFIG;
        }
        case IEMS_EV_PLAN_FOLLOW_NEED: {
            iems_ev_need_pile_t piles[PLAN_MAX];
            map_need(io, piles);
            iems_ev_alloc_need_io_t need_io = {0};
            need_io.piles = piles;
            need_io.count = io->count;
            need_io.limit_kw = io->limit_kw;
            need_io.assigned_kw = assigned;
            return iems_ev_alloc_follow_need(&need_io) == IEMS_EV_NEED_OK ? IEMS_EV_PLAN_OK
                                                                          : IEMS_EV_PLAN_BAD_CONFIG;
        }
    }
    return IEMS_EV_PLAN_BAD_CONFIG;
}

static iems_ev_plan_status_t direct_base(const iems_ev_plan_io_t *io, const double *in_assigned,
                                         double *out_assigned, double *remaining, uint32_t *idle,
                                         const double *order_key) {
    iems_ev_base_pile_t piles[PLAN_MAX];
    for (size_t i = 0; i < io->count; i++) {
        piles[i] = (iems_ev_base_pile_t){0};
        piles[i].valid = io->piles[i].valid;
        piles[i].offline = io->piles[i].offline;
        piles[i].need_kw = clamp_need(io->piles[i].need_kw);
        piles[i].rated_kw = io->piles[i].rated_kw;
        piles[i].min_kw = io->piles[i].min_kw;
        piles[i].assigned_kw = in_assigned[i];
        piles[i].real_power_kw = io->piles[i].real_power_kw;
        piles[i].charge_time_a_s = io->piles[i].charge_time_a_s;
        piles[i].charge_time_b_s = io->piles[i].charge_time_b_s;
    }
    iems_ev_alloc_base_io_t base_io = {0};
    base_io.piles = piles;
    base_io.count = io->count;
    base_io.limit_kw = io->limit_kw;
    base_io.offline_total_kw = io->offline_total_kw;
    base_io.remaining_kw = remaining;
    base_io.idle_count = idle;
    base_io.order_key = order_key;
    if (iems_ev_alloc_base(&base_io) != IEMS_EV_BASE_OK) return IEMS_EV_PLAN_BAD_CONFIG;
    for (size_t i = 0; i < io->count; i++) out_assigned[i] = piles[i].assigned_kw;
    return IEMS_EV_PLAN_OK;
}

typedef struct {
    double assigned[PLAN_MAX];
    double remaining;
    uint32_t idle;
    bool no_weight;
} ref_result_t;

/* Ticket A7 oracle: the same sub-module calls in the same v3 order, written
 * separately from the implementation. */
static iems_ev_plan_status_t direct_pipeline(const iems_ev_plan_io_t *io, ref_result_t *ref) {
    double first[PLAN_MAX] = {0};
    double weight[PLAN_MAX] = {0};
    bool no_weight = false;
    if (direct_first_pass(io, first, &no_weight, weight) != IEMS_EV_PLAN_OK) {
        return IEMS_EV_PLAN_BAD_CONFIG;
    }
    if (io->strategy == IEMS_EV_PLAN_FOLLOW_NEED) {
        for (size_t i = 0; i < io->count; i++) ref->assigned[i] = first[i];
        double assigned_sum = 0.0;
        for (size_t i = 0; i < io->count; i++) {
            if (io->piles[i].valid && !io->piles[i].offline) assigned_sum += first[i];
        }
        double remaining = io->limit_kw - io->offline_total_kw - assigned_sum;
        if (remaining < 0.0) remaining = 0.0;
        ref->remaining = remaining;
        ref->idle = 0;
        ref->no_weight = false;
        return IEMS_EV_PLAN_OK;
    }
    const double *base_key = io->strategy == IEMS_EV_PLAN_AVG ? weight : NULL;
    if (io->strategy == IEMS_EV_PLAN_AVG && no_weight) {
        /* total_weight <= 0: AVG already zeroed every assigned; base is
         * skipped, so remaining is max(limit - offline_total, 0) and idle 0. */
        for (size_t i = 0; i < io->count; i++) ref->assigned[i] = first[i];
        double remaining = io->limit_kw - io->offline_total_kw;
        if (remaining < 0.0) remaining = 0.0;
        ref->remaining = remaining;
        ref->idle = 0;
        ref->no_weight = true;
        return IEMS_EV_PLAN_OK;
    }
    if (direct_base(io, first, ref->assigned, &ref->remaining, &ref->idle, base_key) !=
        IEMS_EV_PLAN_OK) {
        return IEMS_EV_PLAN_BAD_CONFIG;
    }
    ref->no_weight = io->strategy == IEMS_EV_PLAN_AVG ? no_weight : false;
    return IEMS_EV_PLAN_OK;
}

static iems_ev_plan_status_t run_plan(const char *tag, iems_ev_plan_io_t *io) {
    double first[PLAN_MAX] = {0};
    double first_weight[PLAN_MAX] = {0};
    bool first_no_weight = false;
    const iems_ev_plan_status_t probe = direct_first_pass(io, first, &first_no_weight, first_weight);
    const bool base_ran = io->strategy != IEMS_EV_PLAN_FOLLOW_NEED &&
                          !(io->strategy == IEMS_EV_PLAN_AVG && first_no_weight);

    printf("%s strategy=%s count=%zu limit=%.6g offline=%.6g\n", tag, strategy_name(io->strategy),
           io->count, io->limit_kw, io->offline_total_kw);
    printf("  first_pass(status=%d no_weight=%d)=[", (int)probe, (int)first_no_weight);
    for (size_t i = 0; i < io->count; i++) printf("%s%.6g", i == 0 ? "" : ", ", first[i]);
    printf("] base=%s\n", base_ran ? "ran" : "skipped");

    const iems_ev_plan_status_t status = iems_ev_alloc_plan(io);
    printf("  status=%d remaining=%.12g idle=%u no_weight=%d final=[", (int)status,
           io->remaining_kw != NULL ? *io->remaining_kw : 0.0,
           io->idle_count != NULL ? *io->idle_count : 0,
           io->no_weight != NULL ? (int)*io->no_weight : -1);
    for (size_t i = 0; i < io->count; i++) {
        printf("%s%.12g", i == 0 ? "" : ", ", io->assigned_kw[i]);
    }
    printf("]\n");
    return status;
}

static void test_a1_fcfs_then_base(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 10.0, 5.0, 2.0, 5.0, 20, 0),
        pile_make(true, false, 10.0, 5.0, 2.0, 5.0, 10, 0),
    };
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_FCFS;
    io.piles = piles;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    assert_int_equal(run_plan("A1", &io), IEMS_EV_PLAN_OK);
    assert_close_msg(assigned[0], 10.0, "A1 assigned0");
    assert_close_msg(assigned[1], 10.0, "A1 assigned1");
    assert_close_msg(remaining, 80.0, "A1 remaining");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

static void test_a2_avg_then_base(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 30.0, 40.0, 2.0, 5.0, 30, 0),
    };
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_AVG;
    io.piles = piles;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    assert_int_equal(run_plan("A2", &io), IEMS_EV_PLAN_OK);
    assert_close_msg(assigned[0], 10.0, "A2 assigned0");
    assert_close_msg(assigned[1], 30.0, "A2 assigned1");
    assert_close_msg(remaining, 60.0, "A2 remaining");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

static void test_a3_follow_need_skips_base(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 1.0, 100.0, 5.0, 5.0, 20, 0),
        pile_make(true, false, 99.0, 100.0, 1.0, 5.0, 10, 0),
    };
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_FOLLOW_NEED;
    io.piles = piles;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    assert_int_equal(run_plan("A3", &io), IEMS_EV_PLAN_OK);
    assert_close_msg(assigned[0], 0.0, "A3 pile0 below-min share is zero");
    assert_close_msg(assigned[1], 99.0, "A3 pile1 ratio share");
    assert_close_msg(remaining, 1.0, "A3 remaining");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

static void test_a4_follow_need_idle_min(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[1] = {
        pile_make(true, false, 0.0, 10.0, 5.0, 0.0, 0, 0),
    };
    double assigned[1] = {-1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_FOLLOW_NEED;
    io.piles = piles;
    io.count = 1;
    io.limit_kw = 100.0;
    io.offline_total_kw = 20.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    assert_int_equal(run_plan("A4", &io), IEMS_EV_PLAN_OK);
    assert_close_msg(assigned[0], 5.0, "A4 assigned0 idle min");
    assert_close_msg(remaining, 75.0, "A4 remaining = 100 - 20 - 5");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

static void test_a5_strategy_selection(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 100.0, 200.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, 100.0, 200.0, 1.0, 5.0, 20, 0),
    };
    const iems_ev_plan_strategy_t strategies[3] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG,
                                                   IEMS_EV_PLAN_FOLLOW_NEED};
    const char *tags[3] = {"A5 FCFS", "A5 AVG", "A5 FOLLOW_NEED"};
    const double weight0 = 5.55;
    const double weight1 = 6.05;
    const double expect_avg0 = 60.0 * (weight0 / (weight0 + weight1));
    const double expect_avg1 = 60.0 * (weight1 / (weight0 + weight1));

    for (size_t s = 0; s < 3; s++) {
        double assigned[2] = {-1.0, -1.0};
        double remaining = -1.0;
        uint32_t idle = 99;
        bool no_weight = true;
        iems_ev_plan_io_t io = {0};
        io.strategy = strategies[s];
        io.piles = piles;
        io.count = 2;
        io.limit_kw = 60.0;
        io.offline_total_kw = 0.0;
        io.assigned_kw = assigned;
        io.remaining_kw = &remaining;
        io.idle_count = &idle;
        io.no_weight = &no_weight;

        assert_int_equal(run_plan(tags[s], &io), IEMS_EV_PLAN_OK);
        if (strategies[s] == IEMS_EV_PLAN_FCFS) {
            assert_close_msg(assigned[0], 0.0, "A5 FCFS assigned0");
            assert_close_msg(assigned[1], 60.0, "A5 FCFS assigned1");
        } else if (strategies[s] == IEMS_EV_PLAN_AVG) {
            assert_close_msg(assigned[0], expect_avg0, "A5 AVG assigned0");
            assert_close_msg(assigned[1], expect_avg1, "A5 AVG assigned1");
        } else {
            assert_close_msg(assigned[0], 30.0, "A5 FOLLOW_NEED assigned0");
            assert_close_msg(assigned[1], 30.0, "A5 FOLLOW_NEED assigned1");
        }
        assert_close_msg(remaining, 0.0, tags[s]);
        assert_int_equal(idle, 0u);
        assert_false(no_weight);
    }
}

/* A8 (ticket A1): the AVG weight order reaches base. Audit vector: weights
 * 8.844697/4.005303, first pass 4.129820/1.870180, min 5 each, limit 6.
 * AVG pauses the lower-weight pile 1 -> [5,0]; FCFS on the same piles keeps
 * charge time (pile 1, 30 s) and pauses pile 0 -> [0,5]. Both keep 1 kW. */
static void test_a8_avg_order_key(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 50.0, 50.0, 5.0, 10.0, 10, 10),
        pile_make(true, false, 5.0, 10.0, 5.0, 10.0, 30, 30),
    };
    const iems_ev_plan_strategy_t strategies[2] = {IEMS_EV_PLAN_AVG, IEMS_EV_PLAN_FCFS};
    const double expect[2][2] = {{5.0, 0.0}, {0.0, 5.0}};
    const char *tags[2] = {"A8 AVG weight order", "A8 FCFS time order"};

    for (size_t s = 0; s < 2; s++) {
        double assigned[2] = {-1.0, -1.0};
        double remaining = -1.0;
        uint32_t idle = 99;
        bool no_weight = true;
        iems_ev_plan_io_t io = {0};
        io.strategy = strategies[s];
        io.piles = piles;
        io.count = 2;
        io.limit_kw = 6.0;
        io.offline_total_kw = 0.0;
        io.assigned_kw = assigned;
        io.remaining_kw = &remaining;
        io.idle_count = &idle;
        io.no_weight = &no_weight;

        assert_int_equal(run_plan(tags[s], &io), IEMS_EV_PLAN_OK);
        assert_close_msg(assigned[0], expect[s][0], tags[s]);
        assert_close_msg(assigned[1], expect[s][1], tags[s]);
        assert_close_msg(remaining, 1.0, tags[s]);
        assert_int_equal(idle, 0u);
        assert_false(no_weight);
    }
}

/* A8b (ticket A2): a finite negative need is accepted and clamped to 0 before
 * mapping, so FCFS skips it, AVG counts it as 0, and base still fills min 1;
 * FOLLOW_NEED takes its idle branch. limit 5, remaining 4. */
static void test_a8b_negative_need_clamped(void **state) {
    (void)state;
    const iems_ev_plan_pile_t pile = pile_make(true, false, -8.0, 60.0, 1.0, 10.0, 10, 10);
    const iems_ev_plan_strategy_t strategies[3] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG,
                                                   IEMS_EV_PLAN_FOLLOW_NEED};
    const char *tags[3] = {"A8b FCFS negative need", "A8b AVG negative need",
                           "A8b FOLLOW_NEED negative need"};

    for (size_t s = 0; s < 3; s++) {
        double assigned[1] = {-1.0};
        double remaining = -1.0;
        uint32_t idle = 99;
        bool no_weight = true;
        iems_ev_plan_io_t io = {0};
        io.strategy = strategies[s];
        io.piles = &pile;
        io.count = 1;
        io.limit_kw = 5.0;
        io.offline_total_kw = 0.0;
        io.assigned_kw = assigned;
        io.remaining_kw = &remaining;
        io.idle_count = &idle;
        io.no_weight = &no_weight;

        assert_int_equal(run_plan(tags[s], &io), IEMS_EV_PLAN_OK);
        assert_close_msg(assigned[0], 1.0, tags[s]);
        assert_close_msg(remaining, 4.0, tags[s]);
        assert_int_equal(idle, 0u);
        assert_false(no_weight);
    }
}

/* Ticket EV-fix-2 A1: total_weight 0 (the only online pile is idle) is v3's
 * NaN path; EdgeC keeps the valid result: assigned 0, remaining 100, and base
 * (which would fill min 5) must not run. */
static void test_a9_avg_no_weight_skips_base(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[1] = {
        pile_make(true, false, 10.0, 10.0, 5.0, 0.0, 0, 0),
    };
    double assigned[1] = {-1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = false;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_AVG;
    io.piles = piles;
    io.count = 1;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    assert_int_equal(run_plan("A9 AVG no_weight", &io), IEMS_EV_PLAN_OK);
    printf("A9 no_weight=%d total_weight=0 (real_power 0)\n", (int)no_weight);
    assert_true(no_weight);
    assert_close_msg(assigned[0], 0.0, "A9 assigned0 stays 0");
    assert_close_msg(remaining, 100.0, "A9 remaining = max(100 - 0, 0)");
    assert_int_equal(idle, 0u);
}

/* Ticket EV-fix-2 A2: FOLLOW_NEED sums raw needs, so B's -20 lowers the
 * denominator. total_need 30; A = 100*50/30 (under rated 200); B takes the
 * idle branch at min 1; the assigned sum exceeds the limit, so remaining is 0. */
static void test_a10_follow_need_raw_need_sum(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 50.0, 200.0, 1.0, 5.0, 10, 0),
        pile_make(true, false, -20.0, 200.0, 1.0, 5.0, 10, 0),
    };
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_FOLLOW_NEED;
    io.piles = piles;
    io.count = 2;
    io.limit_kw = 100.0;
    io.offline_total_kw = 0.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    printf("A10 raw total_need = 50 + -20 = %.12g\n", 50.0 + -20.0);
    assert_int_equal(run_plan("A10 FOLLOW_NEED raw need", &io), IEMS_EV_PLAN_OK);
    assert_close_msg(assigned[0], 100.0 * (50.0 / 30.0), "A10 A = 100*50/30");
    assert_close_msg(assigned[1], 1.0, "A10 B idle branch min");
    assert_close_msg(remaining, 0.0, "A10 remaining clamps at 0");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

/* Ticket EV-fix-2 A3: EdgeC clamps B's -40 to 0 before mapping into AVG.
 * Hand calculation from the module formulas: avg_demand 50, avg_rated 200,
 * all_time 20; weight A = 1 + 4 + 0.8 + 0.75 + 1.25 = 7.8, weight B = 1 + 0 +
 * 0.8 + 0.75 + 0 = 2.55; A share = 60 * 7.8/10.35 = 45.217391. B need 0 takes
 * no AVG share; base min fill raises it to 1; remaining 60 - 46.217391 =
 * 13.782609. v3 uses the raw -40 in total_need/avg_demand, the utilization
 * term and base's need fill, so its numbers differ; this records the clamp. */
static void test_a11_avg_negative_need_clamp_record(void **state) {
    (void)state;
    const iems_ev_plan_pile_t piles[2] = {
        pile_make(true, false, 100.0, 200.0, 1.0, 10.0, 10, 0),
        pile_make(true, false, -40.0, 200.0, 1.0, 10.0, 10, 0),
    };
    const double weight_a = 7.8;
    const double weight_b = 2.55;
    const double expect_a = 60.0 * (weight_a / (weight_a + weight_b));
    const double expect_remaining = 60.0 - expect_a - 1.0;
    double assigned[2] = {-1.0, -1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = IEMS_EV_PLAN_AVG;
    io.piles = piles;
    io.count = 2;
    io.limit_kw = 60.0;
    io.offline_total_kw = 0.0;
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    assert_int_equal(run_plan("A11 AVG negative need clamped", &io), IEMS_EV_PLAN_OK);
    assert_close_msg(assigned[0], expect_a, "A11 A = 60*7.8/10.35");
    assert_close_msg(assigned[1], 1.0, "A11 B base min fill");
    assert_close_msg(remaining, expect_remaining, "A11 remaining = 60 - A - 1");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

static void check_bad(const char *tag, iems_ev_plan_io_t *io) {
    iems_ev_plan_pile_t before[PLAN_MAX + 1];
    const bool have_piles = io != NULL && io->piles != NULL;
    const size_t pile_count = have_piles ? io->count : 0;
    if (have_piles) memcpy(before, io->piles, pile_count * sizeof(before[0]));

    assert_int_equal(iems_ev_alloc_plan(io), IEMS_EV_PLAN_BAD_CONFIG);

    if (io != NULL) {
        if (io->assigned_kw != NULL) {
            const size_t zeros = io->count < PLAN_MAX ? io->count : PLAN_MAX;
            for (size_t i = 0; i < zeros; i++) {
                assert_true(io->assigned_kw[i] == 0.0);
            }
        }
        if (io->remaining_kw != NULL) assert_true(*io->remaining_kw == 0.0);
        if (io->idle_count != NULL) assert_int_equal(*io->idle_count, 0u);
        if (io->no_weight != NULL) assert_false(*io->no_weight);
        if (have_piles) {
            assert_int_equal(memcmp(before, io->piles, pile_count * sizeof(before[0])), 0);
        }
    }
    printf("%s -> BAD_CONFIG, outputs zeroed, piles unchanged\n", tag);
}

static void io_reset(iems_ev_plan_io_t *io, iems_ev_plan_pile_t *piles, size_t count,
                     double *assigned, double *remaining, uint32_t *idle, bool *no_weight) {
    for (size_t i = 0; i < count; i++) {
        piles[i] = pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0);
        assigned[i] = 7.0;
    }
    *remaining = 7.0;
    *idle = 7;
    *no_weight = true;
    memset(io, 0, sizeof(*io));
    io->strategy = IEMS_EV_PLAN_FCFS;
    io->piles = piles;
    io->count = count;
    io->limit_kw = 100.0;
    io->offline_total_kw = 0.0;
    io->assigned_kw = assigned;
    io->remaining_kw = remaining;
    io->idle_count = idle;
    io->no_weight = no_weight;
}

static void test_a6_bad_config(void **state) {
    (void)state;
    iems_ev_plan_pile_t piles[PLAN_MAX + 1];
    double assigned[PLAN_MAX + 1];
    double remaining;
    uint32_t idle;
    bool no_weight;
    iems_ev_plan_io_t io;

    check_bad("A6 NULL io", NULL);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.piles = NULL;
    check_bad("A6 NULL piles", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.assigned_kw = NULL;
    check_bad("A6 NULL assigned", &io);

    io_reset(&io, piles, PLAN_MAX + 1, assigned, &remaining, &idle, &no_weight);
    check_bad("A6 count MAX+1", &io);
    assert_true(assigned[PLAN_MAX] == 7.0);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.strategy = (iems_ev_plan_strategy_t)3;
    check_bad("A6 strategy 3", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.strategy = (iems_ev_plan_strategy_t)-1;
    check_bad("A6 strategy -1", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.limit_kw = NAN;
    check_bad("A6 NaN limit", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.limit_kw = INFINITY;
    check_bad("A6 inf limit", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.limit_kw = -1.0;
    check_bad("A6 negative limit", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    io.offline_total_kw = -1.0;
    check_bad("A6 negative offline", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].need_kw = NAN;
    check_bad("A6 NaN need", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].rated_kw = -1.0;
    check_bad("A6 negative rated", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].min_kw = NAN;
    check_bad("A6 NaN min", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].real_power_kw = -1.0;
    check_bad("A6 negative real power", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].real_power_kw = INFINITY;
    check_bad("A6 inf real power", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].charge_time_a_s = -1;
    check_bad("A6 negative time A", &io);

    io_reset(&io, piles, 1, assigned, &remaining, &idle, &no_weight);
    piles[0].charge_time_b_s = -1;
    check_bad("A6 negative time B", &io);
}

static void test_a6b_empty_table_ok(void **state) {
    (void)state;
    iems_ev_plan_pile_t piles[1] = {pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 10, 0)};
    const iems_ev_plan_strategy_t strategies[3] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG,
                                                   IEMS_EV_PLAN_FOLLOW_NEED};
    for (size_t s = 0; s < 3; s++) {
        double assigned[1] = {7.0};
        double remaining = -1.0;
        uint32_t idle = 99;
        bool no_weight = !(strategies[s] == IEMS_EV_PLAN_AVG);
        iems_ev_plan_io_t io = {0};
        io.strategy = strategies[s];
        io.piles = piles;
        io.count = 0;
        io.limit_kw = 100.0;
        io.offline_total_kw = 30.0;
        io.assigned_kw = assigned;
        io.remaining_kw = &remaining;
        io.idle_count = &idle;
        io.no_weight = &no_weight;

        assert_int_equal(run_plan("A6b empty", &io), IEMS_EV_PLAN_OK);
        assert_true(assigned[0] == 7.0);
        assert_close_msg(remaining, 70.0, "A6b remaining");
        assert_int_equal(idle, 0u);
        if (strategies[s] == IEMS_EV_PLAN_AVG) {
            assert_true(no_weight);
        } else {
            assert_false(no_weight);
        }
    }
}

/* A6c: v3 covers 31 charging-pile slots, so every strategy allocates all 31. */
static void test_a6c_max_piles_accepts_31(void **state) {
    (void)state;
    iems_ev_plan_pile_t piles[31];
    double assigned[31];
    for (size_t i = 0; i < 31; i++) {
        piles[i] = pile_make(true, false, 1.0, 10.0, 0.0, 1.0, (int64_t)(30 - i), 0);
    }
    printf("A6c MAX=%d count=31\n", PLAN_MAX);
    for (int s = 0; s < 3; s++) {
        for (size_t i = 0; i < 31; i++) assigned[i] = -1.0;
        double remaining = -1.0;
        uint32_t idle = 99;
        bool no_weight = true;
        iems_ev_plan_io_t io = {0};
        io.strategy = (iems_ev_plan_strategy_t)s;
        io.piles = piles;
        io.count = 31;
        io.limit_kw = io.strategy == IEMS_EV_PLAN_AVG ? 100.0 : 31.0;
        io.offline_total_kw = 0.0;
        io.assigned_kw = assigned;
        io.remaining_kw = &remaining;
        io.idle_count = &idle;
        io.no_weight = &no_weight;

        const char *tag = strategy_name(io.strategy);
        printf("A6c %s count=31\n", tag);
        assert_int_equal(iems_ev_alloc_plan(&io), IEMS_EV_PLAN_OK);
        for (size_t i = 0; i < 31; i++) {
            assert_close_msg(assigned[i], 1.0, tag);
        }
        assert_close_msg(remaining, io.strategy == IEMS_EV_PLAN_AVG ? 69.0 : 0.0, tag);
        assert_int_equal(idle, 0u);
        assert_false(no_weight);
    }
}

static uint32_t rng_state = 0x1337c0deu;

static uint32_t next_rand(void) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

static double pick_kw(void) {
    static const double values[] = {0.0,  1e-6, 0.001, 0.5,   1.0,   2.0,   5.0,
                                    10.0, 20.0, 50.0,  100.0, 500.0, 1000.0};
    if (next_rand() % 4 == 0) return (double)(next_rand() % 100000u) / 100.0;
    return values[next_rand() % (sizeof(values) / sizeof(values[0]))];
}

static int64_t pick_time(void) {
    static const int64_t values[] = {0, 1, 2, 9, 10, 20, 100, 600, 3600};
    return values[next_rand() % (sizeof(values) / sizeof(values[0]))];
}

static unsigned property_case(unsigned iter) {
    iems_ev_plan_pile_t piles[PLAN_MAX];
    const uint32_t shape = next_rand() % 6;
    const size_t count = shape == 0 ? 0 : shape == 1 ? 1 : PLAN_MAX;
    const iems_ev_plan_strategy_t strategy = (iems_ev_plan_strategy_t)(next_rand() % 3);
    for (size_t i = 0; i < count; i++) {
        piles[i] = pile_make(next_rand() % 4 != 0, next_rand() % 5 == 0, pick_kw(), pick_kw(),
                             pick_kw(), pick_kw(), pick_time(), pick_time());
    }
    iems_ev_plan_pile_t before[PLAN_MAX];
    memcpy(before, piles, count * sizeof(before[0]));

    double assigned[PLAN_MAX] = {0};
    for (size_t i = 0; i < count; i++) assigned[i] = -1.0;
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_plan_io_t io = {0};
    io.strategy = strategy;
    io.piles = piles;
    io.count = count;
    io.limit_kw = pick_kw();
    io.offline_total_kw = pick_kw();
    io.assigned_kw = assigned;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;

    const iems_ev_plan_status_t status = iems_ev_alloc_plan(&io);
    unsigned violations = 0;
    const char *why = "";
    if (status == IEMS_EV_PLAN_OK) {
        for (size_t i = 0; i < count; i++) {
            if (!isfinite(assigned[i]) || assigned[i] < 0.0) {
                violations++;
                why = "assigned not finite non-negative";
            }
        }
        if (!isfinite(remaining) || remaining < 0.0) {
            violations++;
            why = "remaining not finite non-negative";
        }
        if (strategy != IEMS_EV_PLAN_AVG && no_weight) {
            violations++;
            why = "non-AVG no_weight true";
        }
        if (strategy == IEMS_EV_PLAN_FOLLOW_NEED && idle != 0) {
            violations++;
            why = "FOLLOW_NEED idle_count";
        }
        ref_result_t ref = {0};
        if (direct_pipeline(&io, &ref) != IEMS_EV_PLAN_OK) {
            violations++;
            why = "direct composition failed";
        } else {
            for (size_t i = 0; i < count; i++) {
                if (fabs(assigned[i] - ref.assigned[i]) > EPS) {
                    violations++;
                    why = "assigned differs from direct composition";
                }
            }
            if (fabs(remaining - ref.remaining) > EPS) {
                violations++;
                why = "remaining differs from direct composition";
            }
            if (idle != ref.idle) {
                violations++;
                why = "idle differs from direct composition";
            }
            if (no_weight != ref.no_weight) {
                violations++;
                why = "no_weight differs from direct composition";
            }
        }
    } else {
        const size_t zeros = count < PLAN_MAX ? count : PLAN_MAX;
        for (size_t i = 0; i < zeros; i++) {
            if (assigned[i] != 0.0) {
                violations++;
                why = "BAD_CONFIG assigned not zeroed";
            }
        }
        if (remaining != 0.0 || idle != 0 || no_weight) {
            violations++;
            why = "BAD_CONFIG outputs not zeroed";
        }
    }
    if (memcmp(before, piles, count * sizeof(before[0])) != 0) {
        violations++;
        why = "piles modified";
    }
    if (violations > 0 && iter < 10000) {
        printf("property iter=%u strategy=%s count=%zu status=%d violations=%u %s\n", iter,
               strategy_name(strategy), count, (int)status, violations, why);
        for (size_t i = 0; i < count && i < 4; i++) {
            printf(
                "  pile[%zu] valid=%d offline=%d need=%.6g rated=%.6g min=%.6g real=%.6g "
                "tA=%" PRId64 " tB=%" PRId64 "\n",
                i, (int)piles[i].valid, (int)piles[i].offline, piles[i].need_kw, piles[i].rated_kw,
                piles[i].min_kw, piles[i].real_power_kw, piles[i].charge_time_a_s,
                piles[i].charge_time_b_s);
        }
        printf("  limit=%.6g offline=%.6g assigned0=%.12g remaining=%.12g\n", io.limit_kw,
               io.offline_total_kw, assigned[0], remaining);
    }
    return violations;
}

static void test_a7_property_10k(void **state) {
    (void)state;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const unsigned violations = property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += violations;
        }
    }
    printf("A7 property cases=%d failing_cases=%u failures=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_fcfs_then_base),
        cmocka_unit_test(test_a2_avg_then_base),
        cmocka_unit_test(test_a3_follow_need_skips_base),
        cmocka_unit_test(test_a4_follow_need_idle_min),
        cmocka_unit_test(test_a5_strategy_selection),
        cmocka_unit_test(test_a8_avg_order_key),
        cmocka_unit_test(test_a8b_negative_need_clamped),
        cmocka_unit_test(test_a9_avg_no_weight_skips_base),
        cmocka_unit_test(test_a10_follow_need_raw_need_sum),
        cmocka_unit_test(test_a11_avg_negative_need_clamp_record),
        cmocka_unit_test(test_a6_bad_config),
        cmocka_unit_test(test_a6b_empty_table_ok),
        cmocka_unit_test(test_a6c_max_piles_accepts_31),
        cmocka_unit_test(test_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
