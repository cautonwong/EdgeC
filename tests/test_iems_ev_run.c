/**
 * @file test_iems_ev_run.c
 * @brief P5-03c behavior tests for the two-step pure EV run entry.
 *
 * Expected values come from the ticket five-column spec, v3
 * src/ems/evhub_management.c:556-559, 700-735 and 789-833, and the
 * plan/setpoints vectors documented in their own tests, never from a run of
 * this implementation:
 *   A1: FCFS A1 vector, limit 100, two online piles need 10 / rated 5 / min 2
 *       with times 20 and 10, plus one valid offline pile (offline_power 3)
 *       and one invalid pile. offline_total is derived from the offline pile,
 *       so FCFS first pass [5,5]; base need-fill raises both to 10; remaining
 *       100 - 3 - 20 = 77, idle 0. Control on: online value 10 (assigned), the
 *       offline pile writes 3, the invalid pile is not written.
 *   A1b: FOLLOW_NEED writes only valid online piles, so a valid offline pile
 *       is write=false/value=0 after the setpoints stage; FCFS and AVG on the
 *       same vector still write offline_power 3.
 *   A2: control off skips the allocation entirely. Online value is rated 5,
 *       not assigned; the offline pile writes 3; invalid piles are not
 *       written. assigned is the value for online piles and 0 otherwise, so
 *       assigned [5,0,0] and remaining 100 - 3 - 5 = 92. Invalid plan fields
 *       (NaN/negative need/min/real, negative times) stay OK because they are
 *       never read.
 *   A3: AVG A2 vector, limit 100 -> derived offline_total 0, assigned [10,30],
 *       remaining 60, no_weight false; control on writes value [10,30].
 *   A4: FOLLOW_NEED A3 vector, limit 100 -> assigned [0,99], remaining 1; base
 *       does not run; control on writes [0,99] (a 0 assigned is still written).
 *   A5: common bad-config triggers fail in both control modes; plan-field
 *       triggers fail only with control on, and clear min(count,30) outputs
 *       while leaving the piles unchanged. Finite negative need and limit are
 *       not triggers (A8/A8b).
 *   A6: 10k generated groups (including finite negative need and limit)
 *       compared with the direct plan stage (control on, limit clamped to
 *       max(limit,0)) or the spec NO_STRATEGY mapping (control off), plus the
 *       negative-limit = limit-0 equivalence; 0 counterexamples.
 *
 * 2026-11-28 scope slice (ticket EV audit 11): run validates only the fields
 * its read path touches. New cases are named scope_*: non-participating piles
 * and fields must not fail the tick, participating fields stay strict, the
 * plan keeps its direct strict contract, and the 10k scope property asserts
 * BAD_CONFIG iff a participating field is invalid.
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

#include "iems_ev_alloc_plan.h"
#include "iems_ev_run.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000
#define RUN_MAX IEMS_EV_RUN_MAX_PILES
#define OUT_MAX (RUN_MAX + 1)

typedef struct {
    double assigned[OUT_MAX];
    bool write[OUT_MAX];
    double value[OUT_MAX];
    double remaining;
    uint32_t idle;
    bool no_weight;
} run_out_t;

static iems_ev_run_pile_t run_pile_make(bool valid, bool offline, double need, double rated,
                                        double min, double real, double offline_power,
                                        int64_t time_a, int64_t time_b) {
    iems_ev_run_pile_t pile = {0};
    pile.valid = valid;
    pile.offline = offline;
    pile.need_kw = need;
    pile.rated_kw = rated;
    pile.min_kw = min;
    pile.real_power_kw = real;
    pile.offline_power_kw = offline_power;
    pile.charge_time_a_s = time_a;
    pile.charge_time_b_s = time_b;
    return pile;
}

static void assert_close_msg(double actual, double expected, const char *what) {
    if (!(fabs(actual - expected) <= EPS)) {
        fail_msg("%s: actual %.12f expected %.12f", what, actual, expected);
    }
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

/* v3:556-559 derives the offline total from the offline piles, not the
 * caller. The same derivation in the test is the independent expectation. */
static double derive_offline_total(const iems_ev_run_pile_t *piles, size_t count) {
    double total = 0.0;
    for (size_t i = 0; i < count; i++) {
        if (piles[i].valid && piles[i].offline) total += piles[i].offline_power_kw;
    }
    return total;
}

/* The plan stage called directly; the entry under test composes it with the
 * setpoint stage, so this is the independent expected assigned/remaining. The
 * run contract clears unread plan fields first: an invalid pile is all zero,
 * an offline pile keeps only its flags, an online pile keeps its plan fields.
 * AVG sums charge time over every valid pile, so an offline time must be 0
 * here exactly as it is in the run. */
static iems_ev_plan_status_t plan_stage(const iems_ev_run_pile_t *piles, size_t count,
                                        iems_ev_plan_strategy_t strategy, double limit_kw,
                                        double *assigned_kw, double *remaining_kw,
                                        uint32_t *idle_count, bool *no_weight) {
    iems_ev_plan_pile_t mapped[OUT_MAX];
    for (size_t i = 0; i < count; i++) {
        mapped[i] = (iems_ev_plan_pile_t){0};
        if (!piles[i].valid) continue;
        mapped[i].valid = true;
        mapped[i].offline = piles[i].offline;
        if (piles[i].offline) continue;
        mapped[i].need_kw = piles[i].need_kw;
        mapped[i].rated_kw = piles[i].rated_kw;
        mapped[i].min_kw = piles[i].min_kw;
        mapped[i].real_power_kw = piles[i].real_power_kw;
        mapped[i].charge_time_a_s = piles[i].charge_time_a_s;
        mapped[i].charge_time_b_s = piles[i].charge_time_b_s;
    }
    iems_ev_plan_io_t io = {0};
    io.strategy = strategy;
    io.piles = mapped;
    io.count = count;
    io.limit_kw = limit_kw;
    io.offline_total_kw = derive_offline_total(piles, count);
    io.assigned_kw = assigned_kw;
    io.remaining_kw = remaining_kw;
    io.idle_count = idle_count;
    io.no_weight = no_weight;
    return iems_ev_alloc_plan(&io);
}

static iems_ev_run_status_t run_entry(const iems_ev_run_pile_t *piles, size_t count,
                                      iems_ev_plan_strategy_t strategy, double limit_kw,
                                      bool control_enabled, run_out_t *out) {
    for (size_t i = 0; i < OUT_MAX; i++) {
        out->assigned[i] = -1.0;
        out->write[i] = true;
        out->value[i] = -1.0;
    }
    out->remaining = -1.0;
    out->idle = 99;
    out->no_weight = true;

    iems_ev_run_io_t io = {0};
    io.strategy = strategy;
    io.piles = piles;
    io.count = count;
    io.limit_kw = limit_kw;
    io.control_enabled = control_enabled;
    io.assigned_kw = out->assigned;
    io.write = out->write;
    io.value_kw = out->value;
    io.remaining_kw = &out->remaining;
    io.idle_count = &out->idle;
    io.no_weight = &out->no_weight;
    return iems_ev_alloc_run(&io);
}

/* v3 mapping read straight from the ticket rules, independent of the setpoint
 * module. FOLLOW_NEED clears valid offline piles after the setpoint stage. */
static void spec_setpoint(const iems_ev_run_pile_t *pile, double assigned,
                          iems_ev_plan_strategy_t strategy, bool control, bool *write,
                          double *value) {
    if (!pile->valid) {
        *write = false;
        *value = 0.0;
    } else if (pile->offline) {
        if (control && strategy == IEMS_EV_PLAN_FOLLOW_NEED) {
            *write = false;
            *value = 0.0;
        } else {
            *write = true;
            *value = pile->offline_power_kw;
        }
    } else {
        *write = true;
        *value = control ? assigned : pile->rated_kw;
    }
}

static void print_case(const char *tag, const iems_ev_run_pile_t *piles, size_t count,
                       iems_ev_plan_strategy_t strategy, bool control, double offline_total,
                       const double *plan_assigned, double plan_remaining, uint32_t plan_idle,
                       bool plan_no_weight, const run_out_t *out) {
    printf("%s strategy=%s control=%d count=%zu offline_total=%.6g\n", tag,
           strategy_name(strategy), (int)control, count, offline_total);
    printf("  plan assigned=[");
    for (size_t i = 0; i < count; i++) printf("%s%.12g", i == 0 ? "" : ", ", plan_assigned[i]);
    printf("] remaining=%.12g idle=%u no_weight=%d\n", plan_remaining, plan_idle,
           (int)plan_no_weight);
    printf("  run  assigned=[");
    for (size_t i = 0; i < count; i++) printf("%s%.12g", i == 0 ? "" : ", ", out->assigned[i]);
    printf("] remaining=%.12g idle=%u no_weight=%d\n", out->remaining, out->idle,
           (int)out->no_weight);
    for (size_t i = 0; i < count; i++) {
        printf("  pile[%zu] valid=%d offline=%d need=%.3f rated=%.3f min=%.3f "
               "offline_power=%.3f -> write=%d value=%.3f\n",
               i, (int)piles[i].valid, (int)piles[i].offline, piles[i].need_kw,
               piles[i].rated_kw, piles[i].min_kw, piles[i].offline_power_kw,
               (int)out->write[i], out->value[i]);
    }
}

/* A1: derived offline_total 3; FCFS plan [10,10] / remaining 77, then
 * control-on setpoints. */
static void test_a1_fcfs_plan_then_setpoints(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[4] = {
        run_pile_make(true, false, 10.0, 5.0, 2.0, 5.0, 0.0, 20, 0),
        run_pile_make(true, false, 10.0, 5.0, 2.0, 5.0, 0.0, 10, 0),
        run_pile_make(true, true, 10.0, 9.0, 2.0, 5.0, 3.0, 15, 0),
        run_pile_make(false, false, 10.0, 9.0, 2.0, 5.0, 4.0, 0, 0),
    };
    double plan_assigned[OUT_MAX] = {0};
    double plan_remaining = -1.0;
    uint32_t plan_idle = 99;
    bool plan_no_weight = true;
    assert_int_equal((int)plan_stage(piles, 4, IEMS_EV_PLAN_FCFS, 100.0, plan_assigned,
                                     &plan_remaining, &plan_idle, &plan_no_weight),
                     (int)IEMS_EV_PLAN_OK);

    run_out_t out;
    const iems_ev_run_status_t status =
        run_entry(piles, 4, IEMS_EV_PLAN_FCFS, 100.0, true, &out);
    print_case("A1", piles, 4, IEMS_EV_PLAN_FCFS, true, derive_offline_total(piles, 4),
               plan_assigned, plan_remaining, plan_idle, plan_no_weight, &out);
    assert_int_equal((int)status, (int)IEMS_EV_RUN_OK);

    assert_close_msg(out.assigned[0], 10.0, "A1 assigned0");
    assert_close_msg(out.assigned[1], 10.0, "A1 assigned1");
    assert_close_msg(out.assigned[2], 0.0, "A1 offline assigned");
    assert_close_msg(out.remaining, 77.0, "A1 remaining with derived offline_total");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);

    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 10.0, "A1 online value follows assigned");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 10.0, "A1 online value follows assigned");
    assert_true(out.write[2]);
    assert_close_msg(out.value[2], 3.0, "A1 offline value follows offline_power");
    assert_false(out.write[3]);
    assert_close_msg(out.value[3], 0.0, "A1 invalid not written");

    for (size_t i = 0; i < 4; i++) assert_int_equal((int)out.write[i], (int)piles[i].valid);
    for (size_t i = 4; i < OUT_MAX; i++) {
        assert_close_msg(out.assigned[i], -1.0, "A1 assigned beyond count untouched");
        assert_true(out.write[i]);
        assert_close_msg(out.value[i], -1.0, "A1 value beyond count untouched");
    }
}

/* A1b: FOLLOW_NEED does not write a valid offline pile; FCFS/AVG do. */
static void test_a1b_follow_need_offline_write_surface(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[2] = {
        run_pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 0.0, 10, 0),
        run_pile_make(true, true, 10.0, 9.0, 2.0, 5.0, 3.0, 30, 0),
    };
    const iems_ev_plan_strategy_t strategies[3] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG,
                                                   IEMS_EV_PLAN_FOLLOW_NEED};
    const double expected_assigned[3][2] = {{10.0, 0.0}, {10.0, 0.0}, {20.0, 0.0}};
    const double expected_remaining[3] = {87.0, 87.0, 77.0};

    for (size_t s = 0; s < 3; s++) {
        double plan_assigned[OUT_MAX] = {0};
        double plan_remaining = -1.0;
        uint32_t plan_idle = 99;
        bool plan_no_weight = true;
        assert_int_equal((int)plan_stage(piles, 2, strategies[s], 100.0, plan_assigned,
                                         &plan_remaining, &plan_idle, &plan_no_weight),
                         (int)IEMS_EV_PLAN_OK);

        run_out_t out;
        const iems_ev_run_status_t status =
            run_entry(piles, 2, strategies[s], 100.0, true, &out);
        print_case("A1b", piles, 2, strategies[s], true, derive_offline_total(piles, 2),
                   plan_assigned, plan_remaining, plan_idle, plan_no_weight, &out);
        assert_int_equal((int)status, (int)IEMS_EV_RUN_OK);

        assert_close_msg(out.assigned[0], expected_assigned[s][0], "A1b online assigned");
        assert_close_msg(out.assigned[1], 0.0, "A1b offline assigned");
        assert_close_msg(out.remaining, expected_remaining[s], "A1b remaining");
        assert_true(out.write[0]);
        assert_close_msg(out.value[0], expected_assigned[s][0], "A1b online value");
        if (strategies[s] == IEMS_EV_PLAN_FOLLOW_NEED) {
            assert_false(out.write[1]);
            assert_close_msg(out.value[1], 0.0, "A1b FOLLOW_NEED does not write offline");
        } else {
            assert_true(out.write[1]);
            assert_close_msg(out.value[1], 3.0, "A1b FCFS/AVG writes offline_power");
        }
    }
}

/* A2: control off skips the allocation and never reads plan fields. */
static void test_a2_control_off_skips_plan(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[3] = {
        run_pile_make(true, false, NAN, 5.0, -1.0, INFINITY, 0.0, -1, -1),
        run_pile_make(true, true, -1.0, 9.0, NAN, -1.0, 3.0, -1, -1),
        run_pile_make(false, false, NAN, 9.0, -1.0, NAN, 4.0, -1, -1),
    };

    run_out_t out;
    const iems_ev_run_status_t status =
        run_entry(piles, 3, IEMS_EV_PLAN_FCFS, 100.0, false, &out);
    printf("A2 control off with invalid plan fields, derived offline_total=%.6g\n",
           derive_offline_total(piles, 3));
    printf("  run assigned=[%.12g, %.12g, %.12g] remaining=%.12g idle=%u no_weight=%d\n",
           out.assigned[0], out.assigned[1], out.assigned[2], out.remaining, out.idle,
           (int)out.no_weight);
    for (size_t i = 0; i < 3; i++) {
        printf("  pile[%zu] valid=%d offline=%d rated=%.3f offline_power=%.3f -> write=%d "
               "value=%.3f\n",
               i, (int)piles[i].valid, (int)piles[i].offline, piles[i].rated_kw,
               piles[i].offline_power_kw, (int)out.write[i], out.value[i]);
    }
    assert_int_equal((int)status, (int)IEMS_EV_RUN_OK);

    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 5.0, "A2 control off uses rated, not assigned");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 3.0, "A2 offline still follows offline_power");
    assert_false(out.write[2]);
    assert_close_msg(out.value[2], 0.0, "A2 invalid not written");

    assert_close_msg(out.assigned[0], 5.0, "A2 assigned is the online value");
    assert_close_msg(out.assigned[1], 0.0, "A2 offline assigned is 0");
    assert_close_msg(out.assigned[2], 0.0, "A2 invalid assigned is 0");
    assert_close_msg(out.remaining, 92.0, "A2 remaining excludes the offline total");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);
}

/* A3: AVG plan [10,30] / remaining 60; control-on values follow assigned. */
static void test_a3_avg_plan_then_setpoints(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[2] = {
        run_pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 0.0, 10, 0),
        run_pile_make(true, false, 30.0, 40.0, 2.0, 5.0, 0.0, 30, 0),
    };
    double plan_assigned[OUT_MAX] = {0};
    double plan_remaining = -1.0;
    uint32_t plan_idle = 99;
    bool plan_no_weight = true;
    assert_int_equal((int)plan_stage(piles, 2, IEMS_EV_PLAN_AVG, 100.0, plan_assigned,
                                     &plan_remaining, &plan_idle, &plan_no_weight),
                     (int)IEMS_EV_PLAN_OK);

    run_out_t out;
    const iems_ev_run_status_t status =
        run_entry(piles, 2, IEMS_EV_PLAN_AVG, 100.0, true, &out);
    print_case("A3", piles, 2, IEMS_EV_PLAN_AVG, true, derive_offline_total(piles, 2),
               plan_assigned, plan_remaining, plan_idle, plan_no_weight, &out);
    assert_int_equal((int)status, (int)IEMS_EV_RUN_OK);

    assert_close_msg(out.assigned[0], 10.0, "A3 assigned0");
    assert_close_msg(out.assigned[1], 30.0, "A3 assigned1");
    assert_close_msg(out.remaining, 60.0, "A3 remaining");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);

    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 10.0, "A3 value follows assigned");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 30.0, "A3 value follows assigned");
}

/* A4: FOLLOW_NEED plan [0,99] / remaining 1; base does not run. */
static void test_a4_follow_need_plan_then_setpoints(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[2] = {
        run_pile_make(true, false, 1.0, 100.0, 5.0, 5.0, 0.0, 20, 0),
        run_pile_make(true, false, 99.0, 100.0, 1.0, 5.0, 0.0, 10, 0),
    };
    double plan_assigned[OUT_MAX] = {0};
    double plan_remaining = -1.0;
    uint32_t plan_idle = 99;
    bool plan_no_weight = true;
    assert_int_equal((int)plan_stage(piles, 2, IEMS_EV_PLAN_FOLLOW_NEED, 100.0, plan_assigned,
                                     &plan_remaining, &plan_idle, &plan_no_weight),
                     (int)IEMS_EV_PLAN_OK);

    run_out_t out;
    const iems_ev_run_status_t status =
        run_entry(piles, 2, IEMS_EV_PLAN_FOLLOW_NEED, 100.0, true, &out);
    print_case("A4", piles, 2, IEMS_EV_PLAN_FOLLOW_NEED, true, derive_offline_total(piles, 2),
               plan_assigned, plan_remaining, plan_idle, plan_no_weight, &out);
    assert_int_equal((int)status, (int)IEMS_EV_RUN_OK);

    assert_close_msg(out.assigned[0], 0.0, "A4 assigned0");
    assert_close_msg(out.assigned[1], 99.0, "A4 assigned1");
    assert_close_msg(out.remaining, 1.0, "A4 remaining");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);

    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 0.0, "A4 zero assigned still written");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 99.0, "A4 value follows assigned");
}

/* A8 (ticket A2): a finite negative need is accepted. Plan clamps it to 0 at
 * the strategy mapping, base fills min 1, and the setpoint writes 1. FCFS
 * skips the non-positive need; AVG counts its demand and weight as 0. limit 5,
 * remaining 4. */
static void test_a8_negative_need_ok(void **state) {
    (void)state;
    const iems_ev_run_pile_t pile =
        run_pile_make(true, false, -8.0, 60.0, 1.0, 10.0, 0.0, 10, 10);
    const iems_ev_plan_strategy_t strategies[2] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG};
    const char *tags[2] = {"A8 FCFS negative need", "A8 AVG negative need"};

    for (size_t s = 0; s < 2; s++) {
        run_out_t out;
        assert_int_equal(run_entry(&pile, 1, strategies[s], 5.0, true, &out), IEMS_EV_RUN_OK);
        assert_close_msg(out.assigned[0], 1.0, tags[s]);
        assert_close_msg(out.remaining, 4.0, tags[s]);
        assert_int_equal(out.idle, 0u);
        assert_false(out.no_weight);
        assert_true(out.write[0]);
        assert_close_msg(out.value[0], 1.0, tags[s]);
    }
}

/* A8b (ticket A3): a finite negative limit is accepted. Control on clamps it
 * to 0 before plan: one online pile gets assigned 0, the setpoint still
 * writes it with value 0 (limit=0 equivalence), remaining 0. Control off
 * keeps the NO_STRATEGY write surface: online assigned/value = rated 60, and
 * remaining = max(-20 - 60, 0) = 0. */
static void test_a8b_negative_limit_ok(void **state) {
    (void)state;
    const iems_ev_run_pile_t pile =
        run_pile_make(true, false, 60.0, 60.0, 0.0, 10.0, 0.0, 10, 10);
    const iems_ev_plan_strategy_t strategies[3] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG,
                                                   IEMS_EV_PLAN_FOLLOW_NEED};
    const char *tags[3] = {"A8b FCFS negative limit", "A8b AVG negative limit",
                           "A8b FOLLOW_NEED negative limit"};

    for (size_t s = 0; s < 3; s++) {
        run_out_t out;
        assert_int_equal(run_entry(&pile, 1, strategies[s], -20.0, true, &out), IEMS_EV_RUN_OK);
        assert_close_msg(out.assigned[0], 0.0, tags[s]);
        assert_close_msg(out.remaining, 0.0, tags[s]);
        assert_int_equal(out.idle, 0u);
        assert_false(out.no_weight);
        assert_true(out.write[0]);
        assert_close_msg(out.value[0], 0.0, tags[s]);
    }

    run_out_t out;
    assert_int_equal(run_entry(&pile, 1, IEMS_EV_PLAN_FCFS, -20.0, false, &out), IEMS_EV_RUN_OK);
    assert_close_msg(out.assigned[0], 60.0, "A8b ctrl-off assigned rated");
    assert_close_msg(out.value[0], 60.0, "A8b ctrl-off value rated");
    assert_true(out.write[0]);
    assert_close_msg(out.remaining, 0.0, "A8b ctrl-off remaining");
    assert_int_equal(out.idle, 0u);
}

typedef struct {
    iems_ev_run_pile_t piles[OUT_MAX];
    double assigned[OUT_MAX];
    bool write[OUT_MAX];
    double value[OUT_MAX];
    double remaining;
    uint32_t idle;
    bool no_weight;
    iems_ev_run_io_t io;
} fixture_t;

static void fixture_reset(fixture_t *f, size_t count, bool control) {
    for (size_t i = 0; i < OUT_MAX; i++) {
        f->piles[i] = run_pile_make(true, false, 10.0, 20.0, 1.0, 5.0, 3.0, 10, 0);
        f->assigned[i] = -1.0;
        f->write[i] = true;
        f->value[i] = -1.0;
    }
    f->remaining = -1.0;
    f->idle = 99;
    f->no_weight = true;
    f->io = (iems_ev_run_io_t){0};
    f->io.strategy = IEMS_EV_PLAN_FCFS;
    f->io.piles = f->piles;
    f->io.count = count;
    f->io.limit_kw = 100.0;
    f->io.control_enabled = control;
    f->io.assigned_kw = f->assigned;
    f->io.write = f->write;
    f->io.value_kw = f->value;
    f->io.remaining_kw = &f->remaining;
    f->io.idle_count = &f->idle;
    f->io.no_weight = &f->no_weight;
}

static void check_bad(const char *tag, fixture_t *f) {
    iems_ev_run_pile_t before[OUT_MAX];
    const size_t count = f->io.count;
    memcpy(before, f->piles, count * sizeof(before[0]));

    assert_int_equal((int)iems_ev_alloc_run(&f->io), (int)IEMS_EV_RUN_BAD_CONFIG);

    const size_t bounded = count < RUN_MAX ? count : RUN_MAX;
    for (size_t i = 0; i < bounded; i++) {
        if (f->io.assigned_kw != NULL) assert_close_msg(f->assigned[i], 0.0, tag);
        if (f->io.write != NULL) assert_false(f->write[i]);
        if (f->io.value_kw != NULL) assert_close_msg(f->value[i], 0.0, tag);
    }
    for (size_t i = bounded; i < count; i++) {
        if (f->io.assigned_kw != NULL) assert_close_msg(f->assigned[i], -1.0, tag);
        if (f->io.write != NULL) assert_true(f->write[i]);
        if (f->io.value_kw != NULL) assert_close_msg(f->value[i], -1.0, tag);
    }
    if (f->io.remaining_kw != NULL) assert_close_msg(f->remaining, 0.0, tag);
    if (f->io.idle_count != NULL) assert_int_equal(f->idle, 0u);
    if (f->io.no_weight != NULL) assert_false(f->no_weight);
    assert_memory_equal(before, f->piles, count * sizeof(before[0]));
    printf("%s -> BAD_CONFIG, outputs zeroed min(count,MAX), piles unchanged\n", tag);
}

/* Common triggers fail in both control modes. */
static void check_common_bad(void) {
    fixture_t f;
    const bool modes[2] = {true, false};
    for (size_t m = 0; m < 2; m++) {
        const bool control = modes[m];
        const char *mode = control ? "ctrl-on" : "ctrl-off";

        fixture_reset(&f, 1, control);
        f.io.piles = NULL;
        check_bad("A5 NULL piles", &f);

        fixture_reset(&f, 1, control);
        f.io.assigned_kw = NULL;
        check_bad("A5 NULL assigned", &f);

        fixture_reset(&f, 1, control);
        f.io.write = NULL;
        check_bad("A5 NULL write", &f);

        fixture_reset(&f, 1, control);
        f.io.value_kw = NULL;
        check_bad("A5 NULL value", &f);

        fixture_reset(&f, RUN_MAX + 1, control);
        check_bad("A5 count MAX+1", &f);

        fixture_reset(&f, 1, control);
        f.io.strategy = (iems_ev_plan_strategy_t)3;
        check_bad("A5 strategy 3", &f);

        fixture_reset(&f, 1, control);
        f.io.strategy = (iems_ev_plan_strategy_t)-1;
        check_bad("A5 strategy -1", &f);

        fixture_reset(&f, 1, control);
        f.io.limit_kw = NAN;
        check_bad("A5 NaN limit", &f);

        fixture_reset(&f, 1, control);
        f.io.limit_kw = INFINITY;
        check_bad("A5 inf limit", &f);

        fixture_reset(&f, 1, control);
        f.piles[0].rated_kw = NAN;
        check_bad("A5 NaN rated", &f);

        fixture_reset(&f, 1, control);
        f.piles[0].rated_kw = -1.0;
        check_bad("A5 negative rated", &f);

        fixture_reset(&f, 1, control);
        f.piles[0].rated_kw = INFINITY;
        check_bad("A5 inf rated", &f);

        /* offline_power belongs to an offline pile's read path. On an online
         * pile it is unread, so the bad values now pass (checked below); on a
         * valid offline pile all three stay BAD_CONFIG. */
        fixture_reset(&f, 1, control);
        f.piles[0].offline = true;
        f.piles[0].offline_power_kw = NAN;
        check_bad("A5 offline pile NaN offline power", &f);

        fixture_reset(&f, 1, control);
        f.piles[0].offline = true;
        f.piles[0].offline_power_kw = INFINITY;
        check_bad("A5 offline pile inf offline power", &f);

        fixture_reset(&f, 1, control);
        f.piles[0].offline = true;
        f.piles[0].offline_power_kw = -1.0;
        check_bad("A5 offline pile negative offline power", &f);

        printf("A5 common scope checked for %s\n", mode);
    }
}

/* Plan-field triggers fail only with control on. */
static void check_control_on_plan_bad(void) {
    fixture_t f;
    fixture_reset(&f, 1, true);
    f.piles[0].need_kw = NAN;
    check_bad("A5 ctrl-on NaN need", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].min_kw = NAN;
    check_bad("A5 ctrl-on NaN min", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].min_kw = -1.0;
    check_bad("A5 ctrl-on negative min", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].real_power_kw = -1.0;
    check_bad("A5 ctrl-on negative real power", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].real_power_kw = NAN;
    check_bad("A5 ctrl-on NaN real power", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].real_power_kw = INFINITY;
    check_bad("A5 ctrl-on inf real power", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].charge_time_a_s = -1;
    check_bad("A5 ctrl-on negative time A", &f);

    fixture_reset(&f, 1, true);
    f.piles[0].charge_time_b_s = -1;
    check_bad("A5 ctrl-on negative time B", &f);
}

/* A5: the BAD_CONFIG scope differs by control mode. */
static void test_a5_bad_config(void **state) {
    (void)state;
    printf("A5 NULL io\n");
    assert_int_equal((int)iems_ev_alloc_run(NULL), (int)IEMS_EV_RUN_BAD_CONFIG);

    check_common_bad();
    check_control_on_plan_bad();
}

/* A6c: v3 covers 31 charging-pile slots, so the run allocates and writes 31. */
static void test_a6c_max_piles_accepts_31(void **state) {
    (void)state;
    iems_ev_run_pile_t piles[31];
    for (size_t i = 0; i < 31; i++) {
        piles[i] = run_pile_make(true, false, 1.0, 10.0, 0.0, 1.0, 0.0, (int64_t)i, 0);
    }
    run_out_t out;
    printf("A6c MAX=%d count=31\n", IEMS_EV_RUN_MAX_PILES);
    assert_int_equal((int)run_entry(piles, 31, IEMS_EV_PLAN_FCFS, 31.0, true, &out),
                     (int)IEMS_EV_RUN_OK);
    for (size_t i = 0; i < 31; i++) {
        assert_close_msg(out.assigned[i], 1.0, "A6c count31 assigned");
        assert_true(out.write[i]);
        assert_close_msg(out.value[i], 1.0, "A6c count31 value");
    }
    assert_close_msg(out.remaining, 0.0, "A6c count31 remaining");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);
}

/* Scope A1: a valid offline pile's rated is unread. The audit vector is one
 * offline pile rated NaN / offline_power 3 plus one online pile need 10 /
 * rated 60 / min 1, limit 100 FCFS. Expected: online assigned/value 10,
 * offline write 3, remaining 100 - 3 - 10 = 87. */
static void test_scope_a1_offline_nan_rated(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[2] = {
        run_pile_make(true, true, NAN, NAN, -1.0, INFINITY, 3.0, -1, -1),
        run_pile_make(true, false, 10.0, 60.0, 1.0, 5.0, 0.0, 10, 0),
    };
    printf("scope A1: pile0 class=offline validate={offline_power} "
           "cleared={rated,min,need,real,time}; pile1 class=online "
           "validate={rated,need,min,real,time}\n");

    run_out_t out;
    const iems_ev_run_status_t status =
        run_entry(piles, 2, IEMS_EV_PLAN_FCFS, 100.0, true, &out);
    assert_int_equal((int)status, (int)IEMS_EV_RUN_OK);

    assert_close_msg(out.assigned[0], 0.0, "A1 offline assigned");
    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 3.0, "A1 offline writes offline_power");
    assert_close_msg(out.assigned[1], 10.0, "A1 online assigned");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 10.0, "A1 online value follows assigned");
    assert_close_msg(out.remaining, 87.0, "A1 remaining = 100 - 3 - 10");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);
}

/* Scope A2: an invalid pile's fields are never read. One all-NaN invalid pile
 * plus the same normal online pile passes in both control modes; the online
 * result is unchanged and the invalid pile is not written. */
static void test_scope_a2_invalid_garbage(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[2] = {
        run_pile_make(false, false, NAN, NAN, NAN, NAN, NAN, -1, -1),
        run_pile_make(true, false, 10.0, 60.0, 1.0, 5.0, 0.0, 10, 0),
    };
    printf("scope A2: pile0 class=invalid validate={} pile1 class=online\n");

    run_out_t on;
    assert_int_equal((int)run_entry(piles, 2, IEMS_EV_PLAN_FCFS, 100.0, true, &on),
                     (int)IEMS_EV_RUN_OK);
    assert_close_msg(on.assigned[0], 0.0, "A2 ctrl-on invalid assigned");
    assert_false(on.write[0]);
    assert_close_msg(on.value[0], 0.0, "A2 ctrl-on invalid not written");
    assert_close_msg(on.assigned[1], 10.0, "A2 ctrl-on online assigned");
    assert_true(on.write[1]);
    assert_close_msg(on.value[1], 10.0, "A2 ctrl-on online value");
    assert_close_msg(on.remaining, 90.0, "A2 ctrl-on remaining");
    assert_int_equal(on.idle, 0u);
    assert_false(on.no_weight);

    run_out_t off;
    assert_int_equal((int)run_entry(piles, 2, IEMS_EV_PLAN_FCFS, 100.0, false, &off),
                     (int)IEMS_EV_RUN_OK);
    assert_close_msg(off.assigned[0], 0.0, "A2 ctrl-off invalid assigned");
    assert_false(off.write[0]);
    assert_close_msg(off.value[0], 0.0, "A2 ctrl-off invalid not written");
    assert_close_msg(off.assigned[1], 60.0, "A2 ctrl-off online assigned is rated");
    assert_true(off.write[1]);
    assert_close_msg(off.value[1], 60.0, "A2 ctrl-off online value is rated");
    assert_close_msg(off.remaining, 40.0, "A2 ctrl-off remaining = 100 - 60");
    assert_int_equal(off.idle, 0u);
    assert_false(off.no_weight);
}

/* Scope A3: the fields run actually reads stay strict. */
static void test_scope_a3_participating_strict(void **state) {
    (void)state;
    const bool modes[2] = {true, false};
    for (size_t m = 0; m < 2; m++) {
        const bool control = modes[m];

        fixture_t f;
        fixture_reset(&f, 1, control);
        f.piles[0].offline = true;
        f.piles[0].offline_power_kw = NAN;
        check_bad("A3 offline offline_power NaN", &f);

        fixture_reset(&f, 1, control);
        f.piles[0].rated_kw = NAN;
        check_bad("A3 online rated NaN", &f);
    }

    fixture_t f;
    fixture_reset(&f, 1, true);
    f.piles[0].real_power_kw = -1.0;
    check_bad("A3 ctrl-on online real -1 (fail-closed deviation)", &f);
}

/* Scope A4: control off reads only the online rated and the offline
 * offline_power. Everything else may be garbage. */
static void test_scope_a4_control_off_read_set(void **state) {
    (void)state;
    const iems_ev_run_pile_t piles[2] = {
        run_pile_make(true, true, NAN, NAN, -1.0, INFINITY, 3.0, -1, -1),
        run_pile_make(true, false, NAN, 5.0, -1.0, INFINITY, NAN, -1, -1),
    };
    printf("scope A4: pile0 class=offline validate={offline_power} "
           "cleared={rated,min,need,real,time}; pile1 class=online "
           "validate={rated} (control off)\n");

    run_out_t out;
    assert_int_equal((int)run_entry(piles, 2, IEMS_EV_PLAN_FCFS, 100.0, false, &out),
                     (int)IEMS_EV_RUN_OK);
    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 3.0, "A4 offline value is offline_power");
    assert_close_msg(out.assigned[0], 0.0, "A4 offline assigned");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 5.0, "A4 online value is rated");
    assert_close_msg(out.assigned[1], 5.0, "A4 online assigned is rated");
    assert_close_msg(out.remaining, 92.0, "A4 remaining = 100 - 3 - 5");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);

    fixture_t f;
    fixture_reset(&f, 1, false);
    f.piles[0].rated_kw = NAN;
    check_bad("A4 ctrl-off online rated NaN", &f);
}

/* Scope A5: the plan's direct contract stays strict over every pile and field.
 * The same offline pile that run now accepts makes a direct plan call fail. */
static void test_scope_a5_plan_direct_strict(void **state) {
    (void)state;
    iems_ev_plan_pile_t plan_pile = {0};
    plan_pile.valid = true;
    plan_pile.offline = true;
    plan_pile.need_kw = 10.0;
    plan_pile.rated_kw = NAN;
    plan_pile.min_kw = 1.0;
    plan_pile.real_power_kw = 5.0;
    plan_pile.charge_time_a_s = 10;

    double plan_assigned[1] = {-1.0};
    iems_ev_plan_io_t plan_io = {0};
    plan_io.strategy = IEMS_EV_PLAN_FCFS;
    plan_io.piles = &plan_pile;
    plan_io.count = 1;
    plan_io.limit_kw = 100.0;
    plan_io.offline_total_kw = 3.0;
    plan_io.assigned_kw = plan_assigned;
    printf("scope A5: direct plan with the offline pile kept as-is -> BAD_CONFIG\n");
    assert_int_equal((int)iems_ev_alloc_plan(&plan_io), (int)IEMS_EV_PLAN_BAD_CONFIG);
    assert_close_msg(plan_assigned[0], 0.0, "A5 plan BAD_CONFIG zeroes assigned");
}

/* Scope rule 1: an online pile's offline_power is unread in both control
 * modes, so bad values no longer fail the tick. */
static void test_scope_online_offline_power_unread(void **state) {
    (void)state;
    const double garbage[3] = {NAN, INFINITY, -1.0};
    const bool modes[2] = {true, false};
    for (size_t m = 0; m < 2; m++) {
        const bool control = modes[m];
        for (size_t g = 0; g < 3; g++) {
            fixture_t f;
            fixture_reset(&f, 1, control);
            f.piles[0].offline_power_kw = garbage[g];
            printf("scope online offline_power unread: control=%d value=%g\n",
                   (int)control, garbage[g]);
            assert_int_equal((int)iems_ev_alloc_run(&f.io), (int)IEMS_EV_RUN_OK);
            assert_true(f.write[0]);
            if (control) {
                assert_close_msg(f.assigned[0], 10.0, "unread offline_power ctrl-on assigned");
                assert_close_msg(f.value[0], 10.0, "unread offline_power ctrl-on value");
                assert_close_msg(f.remaining, 90.0, "unread offline_power ctrl-on remaining");
            } else {
                assert_close_msg(f.assigned[0], 20.0, "unread offline_power ctrl-off assigned");
                assert_close_msg(f.value[0], 20.0, "unread offline_power ctrl-off value");
                assert_close_msg(f.remaining, 80.0, "unread offline_power ctrl-off remaining");
            }
            assert_int_equal(f.idle, 0u);
            assert_false(f.no_weight);
        }
    }
}

static uint32_t rng_state = 0x5E7B01C3u;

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

static double pick_need(void) {
    const double need = pick_kw();
    return next_rand() % 3 == 0 ? -need : need;
}

static double pick_limit(void) {
    const double limit = pick_kw();
    return next_rand() % 5 == 0 ? -limit : limit;
}

static int64_t pick_time(void) {
    static const int64_t values[] = {0, 1, 2, 9, 10, 20, 100, 600, 3600};
    return values[next_rand() % (sizeof(values) / sizeof(values[0]))];
}

static void generate_case(iems_ev_run_pile_t *piles, size_t *count,
                          iems_ev_plan_strategy_t *strategy, bool *control, double *limit_kw) {
    const uint32_t shape = next_rand() % 6;
    *count = shape == 0 ? 0 : shape == 1 ? 1 : RUN_MAX;
    *strategy = (iems_ev_plan_strategy_t)(next_rand() % 3);
    *control = next_rand() & 1u;
    for (size_t i = 0; i < *count; i++) {
        piles[i] = run_pile_make(next_rand() % 4 != 0, next_rand() % 5 == 0, pick_need(),
                                 pick_kw(), pick_kw(), pick_kw(), pick_kw(), pick_time(),
                                 pick_time());
    }
    *limit_kw = pick_limit();
}

static unsigned property_case(unsigned iter) {
    iems_ev_run_pile_t piles[OUT_MAX];
    size_t count = 0;
    iems_ev_plan_strategy_t strategy = IEMS_EV_PLAN_FCFS;
    bool control = false;
    double limit_kw = 0.0;
    generate_case(piles, &count, &strategy, &control, &limit_kw);
    const double offline_total = derive_offline_total(piles, count);

    iems_ev_run_pile_t before[OUT_MAX];
    memcpy(before, piles, count * sizeof(before[0]));

    double plan_assigned[OUT_MAX] = {0};
    double plan_remaining = -1.0;
    uint32_t plan_idle = 99;
    bool plan_no_weight = true;
    iems_ev_plan_status_t plan_status = IEMS_EV_PLAN_OK;
    /* Ticket rule 4: control on clamps a negative limit to 0 before plan. */
    const double plan_limit = limit_kw > 0.0 ? limit_kw : 0.0;
    if (control) {
        plan_status = plan_stage(piles, count, strategy, plan_limit, plan_assigned,
                                 &plan_remaining, &plan_idle, &plan_no_weight);
    }

    double expected_assigned[OUT_MAX] = {0};
    double expected_sum = 0.0;
    uint32_t expected_idle = 0;
    bool expected_no_weight = false;
    if (control) {
        for (size_t i = 0; i < count; i++) expected_assigned[i] = plan_assigned[i];
        expected_idle = plan_idle;
        expected_no_weight = plan_no_weight;
    } else {
        for (size_t i = 0; i < count; i++) {
            if (piles[i].valid && !piles[i].offline) {
                expected_assigned[i] = piles[i].rated_kw;
                expected_sum += piles[i].rated_kw;
            }
        }
    }
    double expected_remaining = plan_remaining;
    if (!control) {
        expected_remaining = limit_kw - offline_total - expected_sum;
        if (expected_remaining < 0.0) expected_remaining = 0.0;
    }

    run_out_t first;
    const iems_ev_run_status_t status =
        run_entry(piles, count, strategy, limit_kw, control, &first);
    run_out_t second;
    const iems_ev_run_status_t status_again =
        run_entry(piles, count, strategy, limit_kw, control, &second);

    unsigned violations = 0;
    const char *why = "";
    if (plan_status != IEMS_EV_PLAN_OK) {
        violations++;
        why = "direct plan stage failed";
    }
    if (status != IEMS_EV_RUN_OK || status_again != IEMS_EV_RUN_OK) {
        violations++;
        why = "run status";
    }
    for (size_t i = 0; i < count; i++) {
        bool expected_write = false;
        double expected_value = 0.0;
        spec_setpoint(&before[i], expected_assigned[i], strategy, control, &expected_write,
                      &expected_value);
        if (!isfinite(first.assigned[i]) || first.assigned[i] < 0.0) {
            violations++;
            why = "assigned not finite non-negative";
        }
        if (fabs(first.assigned[i] - expected_assigned[i]) > EPS) {
            violations++;
            why = "assigned differs from oracle";
        }
        if (first.write[i] != expected_write) {
            violations++;
            why = "write differs from spec";
        }
        if (first.value[i] != expected_value) {
            violations++;
            why = "value differs from spec";
        }
        if (!before[i].valid && first.value[i] != 0.0) {
            violations++;
            why = "invalid value";
        }
        if (first.assigned[i] != second.assigned[i] || first.write[i] != second.write[i] ||
            first.value[i] != second.value[i]) {
            violations++;
            why = "not deterministic";
        }
    }
    if (!isfinite(first.remaining) || first.remaining < 0.0) {
        violations++;
        why = "remaining not finite non-negative";
    }
    if (fabs(first.remaining - expected_remaining) > EPS) {
        violations++;
        why = "remaining differs from oracle";
    }
    if (first.idle != expected_idle) {
        violations++;
        why = "idle differs from oracle";
    }
    if (first.no_weight != expected_no_weight) {
        violations++;
        why = "no_weight differs from oracle";
    }
    for (size_t i = count; i < OUT_MAX; i++) {
        if (first.assigned[i] != -1.0 || !first.write[i] || first.value[i] != -1.0) {
            violations++;
            why = "outputs beyond count changed";
        }
    }
    /* A6 negative-limit equivalence: a negative limit behaves exactly like 0. */
    if (limit_kw < 0.0) {
        run_out_t zero;
        if (run_entry(piles, count, strategy, 0.0, control, &zero) != IEMS_EV_RUN_OK) {
            violations++;
            why = "negative limit: limit 0 run failed";
        }
        for (size_t i = 0; i < count; i++) {
            if (first.assigned[i] != zero.assigned[i] || first.write[i] != zero.write[i] ||
                first.value[i] != zero.value[i]) {
                violations++;
                why = "negative limit differs from 0";
            }
        }
        if (first.remaining != zero.remaining || first.idle != zero.idle ||
            first.no_weight != zero.no_weight) {
            violations++;
            why = "negative limit outputs differ from 0";
        }
    }
    if (memcmp(before, piles, count * sizeof(before[0])) != 0) {
        violations++;
        why = "piles modified";
    }
    if (violations > 0) {
        printf("property iter=%u strategy=%s count=%zu control=%d status=%d/%d violations=%u %s\n",
               iter, strategy_name(strategy), count, (int)control, (int)status, (int)status_again,
               violations, why);
        for (size_t i = 0; i < count && i < 4; i++) {
            printf("  pile[%zu] valid=%d offline=%d need=%.6g rated=%.6g min=%.6g real=%.6g "
                   "offline_power=%.6g\n",
                   i, (int)piles[i].valid, (int)piles[i].offline, piles[i].need_kw,
                   piles[i].rated_kw, piles[i].min_kw, piles[i].real_power_kw,
                   piles[i].offline_power_kw);
        }
        printf("  limit=%.6g offline_total=%.6g run_assigned0=%.12g expected_assigned0=%.12g "
               "remaining=%.12g expected_remaining=%.12g\n",
               limit_kw, offline_total, first.assigned[0], expected_assigned[0], first.remaining,
               expected_remaining);
    }
    return violations;
}

/* A6: 10k random groups (0/1/MAX piles, three strategies, both control modes)
 * against the direct plan stage or the spec NO_STRATEGY mapping. */
static void test_a6_property_10k(void **state) {
    (void)state;
    rng_state = 0x5E7B01C3u;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const unsigned violations = property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += violations;
        }
    }
    printf("A6 property cases=%d failing_cases=%u violations=%u\n", PROPERTY_CASES,
           failing_cases, failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

/* Scope A7: 10k groups whose garbage can land on any field. The spec's
 * expected status follows the read path only: invalid piles read nothing,
 * offline piles read offline_power, online piles read rated (and the plan
 * fields with control on). */
static uint32_t scope_rng = 0x1A2B3C4Du;

static uint32_t scope_rand(void) {
    /* xorshift32: the LCG's low bits are correlated, so `% 4` would never
     * produce the 1/2-pile shapes this property needs. */
    scope_rng ^= scope_rng << 13;
    scope_rng ^= scope_rng >> 17;
    scope_rng ^= scope_rng << 5;
    return scope_rng;
}

static double scope_garbage_kw(void) {
    static const double values[] = {0.0,  1e-6,   0.001,   0.5,  1.0,   2.0,      5.0,
                                    10.0, 20.0,   60.0,    100.0, 1000.0, 1e6,
                                    -1.0, -10.0,  -1000.0, NAN,  INFINITY, -INFINITY};
    return values[scope_rand() % (sizeof(values) / sizeof(values[0]))];
}

static int64_t scope_garbage_time(void) {
    static const int64_t values[] = {0, 1, 2, 10, 100, 1000, -1};
    return values[scope_rand() % (sizeof(values) / sizeof(values[0]))];
}

static void scope_generate_case(iems_ev_run_pile_t *piles, size_t *count,
                                iems_ev_plan_strategy_t *strategy, bool *control,
                                double *limit_kw) {
    static const size_t shapes[] = {0, 1, 2, 3, RUN_MAX};
    *count = shapes[scope_rand() % (sizeof(shapes) / sizeof(shapes[0]))];
    *strategy = (iems_ev_plan_strategy_t)(scope_rand() % 3);
    *control = scope_rand() & 1u;
    *limit_kw = scope_rand() % 16u == 0
                    ? (scope_rand() & 1u ? NAN : INFINITY)
                    : scope_garbage_kw();
    for (size_t i = 0; i < *count; i++) {
        piles[i] = run_pile_make(scope_rand() % 4 != 0, scope_rand() % 3 == 0,
                                 scope_garbage_kw(), scope_garbage_kw(), scope_garbage_kw(),
                                 scope_garbage_kw(), scope_garbage_kw(), scope_garbage_time(),
                                 scope_garbage_time());
    }
}

/* Ticket rule 1, written as a predicate over the input alone. */
static bool scope_pile_bad(const iems_ev_run_pile_t *pile, bool control) {
    if (!pile->valid) return false;
    if (pile->offline) {
        return !(isfinite(pile->offline_power_kw) && pile->offline_power_kw >= 0.0);
    }
    if (!(isfinite(pile->rated_kw) && pile->rated_kw >= 0.0)) return true;
    if (!control) return false;
    return !(isfinite(pile->need_kw) && isfinite(pile->min_kw) &&
             isfinite(pile->real_power_kw) && pile->min_kw >= 0.0 &&
             pile->real_power_kw >= 0.0 && pile->charge_time_a_s >= 0 &&
             pile->charge_time_b_s >= 0);
}

/* Ticket rule 2: the plan receives cleared piles. Only the online class keeps
 * its plan fields. */
static iems_ev_plan_status_t scope_plan_stage(const iems_ev_run_pile_t *piles, size_t count,
                                              iems_ev_plan_strategy_t strategy, double limit_kw,
                                              double *assigned_kw, double *remaining_kw,
                                              uint32_t *idle_count, bool *no_weight) {
    iems_ev_plan_pile_t mapped[OUT_MAX];
    for (size_t i = 0; i < count; i++) {
        mapped[i] = (iems_ev_plan_pile_t){0};
        if (!piles[i].valid) continue;
        mapped[i].valid = true;
        mapped[i].offline = piles[i].offline;
        if (piles[i].offline) continue;
        mapped[i].need_kw = piles[i].need_kw;
        mapped[i].rated_kw = piles[i].rated_kw;
        mapped[i].min_kw = piles[i].min_kw;
        mapped[i].real_power_kw = piles[i].real_power_kw;
        mapped[i].charge_time_a_s = piles[i].charge_time_a_s;
        mapped[i].charge_time_b_s = piles[i].charge_time_b_s;
    }
    iems_ev_plan_io_t io = {0};
    io.strategy = strategy;
    io.piles = mapped;
    io.count = count;
    io.limit_kw = limit_kw;
    io.offline_total_kw = derive_offline_total(piles, count);
    io.assigned_kw = assigned_kw;
    io.remaining_kw = remaining_kw;
    io.idle_count = idle_count;
    io.no_weight = no_weight;
    return iems_ev_alloc_plan(&io);
}

static unsigned scope_property_case(unsigned iter) {
    iems_ev_run_pile_t piles[OUT_MAX];
    size_t count = 0;
    iems_ev_plan_strategy_t strategy = IEMS_EV_PLAN_FCFS;
    bool control = false;
    double limit_kw = 0.0;
    scope_generate_case(piles, &count, &strategy, &control, &limit_kw);

    bool expect_bad = !isfinite(limit_kw);
    for (size_t i = 0; i < count; i++) {
        if (scope_pile_bad(&piles[i], control)) expect_bad = true;
    }

    iems_ev_run_pile_t before[OUT_MAX];
    memcpy(before, piles, count * sizeof(before[0]));

    run_out_t first;
    const iems_ev_run_status_t status =
        run_entry(piles, count, strategy, limit_kw, control, &first);
    run_out_t second;
    const iems_ev_run_status_t status_again =
        run_entry(piles, count, strategy, limit_kw, control, &second);

    unsigned violations = 0;
    const char *why = "";

    if (expect_bad) {
        if (status != IEMS_EV_RUN_BAD_CONFIG || status_again != IEMS_EV_RUN_BAD_CONFIG) {
            violations++;
            why = "expected BAD_CONFIG";
        }
        for (size_t i = 0; i < count; i++) {
            if (first.assigned[i] != 0.0 || first.write[i] || first.value[i] != 0.0) {
                violations++;
                why = "BAD_CONFIG outputs not zeroed";
            }
        }
        if (first.remaining != 0.0 || first.idle != 0u || first.no_weight) {
            violations++;
            why = "BAD_CONFIG summary not zeroed";
        }
    } else {
        if (status != IEMS_EV_RUN_OK || status_again != IEMS_EV_RUN_OK) {
            violations++;
            why = "expected OK";
        }

        double expected_assigned[OUT_MAX] = {0};
        double expected_remaining = -1.0;
        uint32_t expected_idle = 0;
        bool expected_no_weight = false;
        if (control) {
            const double plan_limit = limit_kw > 0.0 ? limit_kw : 0.0;
            if (scope_plan_stage(piles, count, strategy, plan_limit, expected_assigned,
                                 &expected_remaining, &expected_idle, &expected_no_weight) !=
                IEMS_EV_PLAN_OK) {
                violations++;
                why = "cleared plan oracle failed";
            }
        } else {
            double assigned_sum = 0.0;
            for (size_t i = 0; i < count; i++) {
                if (piles[i].valid && !piles[i].offline) {
                    expected_assigned[i] = piles[i].rated_kw;
                    assigned_sum += piles[i].rated_kw;
                }
            }
            expected_remaining = limit_kw - derive_offline_total(piles, count) - assigned_sum;
            if (expected_remaining < 0.0) expected_remaining = 0.0;
        }

        for (size_t i = 0; i < count; i++) {
            bool expected_write = false;
            double expected_value = 0.0;
            spec_setpoint(&before[i], expected_assigned[i], strategy, control, &expected_write,
                          &expected_value);
            if (!isfinite(first.assigned[i]) || first.assigned[i] < 0.0) {
                violations++;
                why = "assigned not finite non-negative";
            }
            if (fabs(first.assigned[i] - expected_assigned[i]) > EPS) {
                violations++;
                why = "assigned differs from oracle";
            }
            if (first.write[i] != expected_write) {
                violations++;
                why = "write differs from spec";
            }
            if (first.value[i] != expected_value) {
                violations++;
                why = "value differs from spec";
            }
            if (!before[i].valid && first.value[i] != 0.0) {
                violations++;
                why = "invalid value";
            }
            if (first.assigned[i] != second.assigned[i] || first.write[i] != second.write[i] ||
                first.value[i] != second.value[i]) {
                violations++;
                why = "not deterministic";
            }
        }
        if (!isfinite(first.remaining) || first.remaining < 0.0) {
            violations++;
            why = "remaining not finite non-negative";
        }
        if (fabs(first.remaining - expected_remaining) > EPS) {
            violations++;
            why = "remaining differs from oracle";
        }
        if (first.idle != expected_idle) {
            violations++;
            why = "idle differs from oracle";
        }
        if (first.no_weight != expected_no_weight) {
            violations++;
            why = "no_weight differs from oracle";
        }
    }

    for (size_t i = count; i < OUT_MAX; i++) {
        if (first.assigned[i] != -1.0 || !first.write[i] || first.value[i] != -1.0) {
            violations++;
            why = "outputs beyond count changed";
        }
    }
    if (memcmp(before, piles, count * sizeof(before[0])) != 0) {
        violations++;
        why = "piles modified";
    }
    static unsigned printed = 0;
    if (violations > 0 && printed < 5) {
        printed++;
        printf("scope property iter=%u strategy=%s count=%zu control=%d expect_bad=%d "
               "status=%d/%d violations=%u %s\n",
               iter, strategy_name(strategy), count, (int)control, (int)expect_bad,
               (int)status, (int)status_again, violations, why);
        for (size_t i = 0; i < count && i < 4; i++) {
            printf("  pile[%zu] valid=%d offline=%d need=%.6g rated=%.6g min=%.6g real=%.6g "
                   "offline_power=%.6g time=%lld/%lld\n",
                   i, (int)piles[i].valid, (int)piles[i].offline, piles[i].need_kw,
                   piles[i].rated_kw, piles[i].min_kw, piles[i].real_power_kw,
                   piles[i].offline_power_kw, (long long)piles[i].charge_time_a_s,
                   (long long)piles[i].charge_time_b_s);
        }
        printf("  limit=%.6g run_assigned0=%.12g remaining=%.12g\n", limit_kw, first.assigned[0],
               first.remaining);
    }
    return violations;
}

/* Scope A7: BAD_CONFIG iff a participating field is invalid; 0 counterexamples. */
static void test_scope_a7_property_10k(void **state) {
    (void)state;
    scope_rng = 0x1A2B3C4Du;
    unsigned failing_cases = 0;
    unsigned failures = 0;
    for (unsigned iter = 0; iter < PROPERTY_CASES; iter++) {
        const unsigned violations = scope_property_case(iter);
        if (violations > 0) {
            failing_cases++;
            failures += violations;
        }
    }
    printf("scope A7 property cases=%d failing_cases=%u violations=%u\n", PROPERTY_CASES,
           failing_cases, failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_fcfs_plan_then_setpoints),
        cmocka_unit_test(test_a1b_follow_need_offline_write_surface),
        cmocka_unit_test(test_a2_control_off_skips_plan),
        cmocka_unit_test(test_a3_avg_plan_then_setpoints),
        cmocka_unit_test(test_a4_follow_need_plan_then_setpoints),
        cmocka_unit_test(test_a8_negative_need_ok),
        cmocka_unit_test(test_a8b_negative_limit_ok),
        cmocka_unit_test(test_a5_bad_config),
        cmocka_unit_test(test_a6c_max_piles_accepts_31),
        cmocka_unit_test(test_scope_a1_offline_nan_rated),
        cmocka_unit_test(test_scope_a2_invalid_garbage),
        cmocka_unit_test(test_scope_a3_participating_strict),
        cmocka_unit_test(test_scope_a4_control_off_read_set),
        cmocka_unit_test(test_scope_a5_plan_direct_strict),
        cmocka_unit_test(test_scope_online_offline_power_unread),
        cmocka_unit_test(test_a6_property_10k),
        cmocka_unit_test(test_scope_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
