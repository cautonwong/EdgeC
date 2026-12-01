/**
 * @file test_iems_ev_hub_step.c
 * @brief P5-03c behavior tests for the one-tick pure EV hub entry.
 *
 * Expected values come from the ticket five-column spec, v3
 * src/ems/evhub_management.c:791-837,884-889, and the documented vectors of
 * iems_ev_hub_piles, iems_ev_alloc_run and its plan/setpoint modules, never
 * from a run of this implementation:
 *   A1: the run A1 vector expressed as hub-piles samples (two online piles
 *       need 10 / rated 5 / min 2 / real 5 with times 20 and 10, one offline
 *       pile with offline_power 3, one non-enumerated pile), limit 100 FCFS,
 *       control on. The assembled table is [10/5/2/5/20, 10/5/2/5/10, offline
 *       3, zero]; the run side is [10,10,0,0] / values [10,10,3,0] / remaining
 *       77. A1b feeds the hub-piles A1/A2 input (type 1160 -> rated 160, need
 *       20 + (-8) = 12): FCFS assigns and writes 12, remaining 88.
 *   A2: the parity AVG vector (need 50/5, rated 50/10, min 5, real 10, times
 *       10/10 and 30/30) through the whole chain, limit 6: weights
 *       8.844697/4.005303, AVG [5,0], remaining 1; values [5,0].
 *   A3: raw 0x7801 gives need -8. Control on limit 5 -> base min fill assigns
 *       1 (remaining 4). Control on limit -20 -> assigned/value 0, remaining
 *       0. Control off limit -20 -> rated 60 written, remaining 0.
 *   A4: a hub-piles rejection (present NaN rated) and a run rejection (bad
 *       strategy) both zero every output, piles_out included; NULL io/piles/
 *       piles_out/assigned and count MAX+1 are BAD_CONFIG with only the MAX
 *       entries the stages can index cleared.
 *   A5: control off writes the NO_STRATEGY surface for every strategy: online
 *       rated 60, offline offline_power 3, invalid not written, remaining
 *       100 - 3 - 60 = 37. Control-on FOLLOW_NEED still clears the offline
 *       write.
 *   A6: the API carries no phase state; the caller passes only the limit. The
 *       entry is deterministic, leaves the input samples untouched, and count
 *       0 with NULL piles_out is OK (remaining = limit).
 *   A7: 10k generated groups compared field by field with the independent
 *       composition of iems_ev_hub_piles_build then iems_ev_alloc_run; 0
 *       counterexamples.
 *
 * Contract notes (ticket rule 4): control_enabled false is v3 NO_STRATEGY.
 * v3 writes that surface once (`first_time`); this entry returns the plan
 * every tick and the hub folds the first_time write. With the charging-pile
 * power-control master switch off (PCU_EN_CTRL == 0) the caller must not call
 * this entry at all, which is not the control_enabled false case.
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

#include "iems_ev_hub_step.h"

#define EPS 1e-9
#define PROPERTY_CASES 10000
#define MAX_PILES IEMS_EV_RUN_MAX_PILES
#define OUT_MAX (MAX_PILES + 1)

typedef struct {
    iems_ev_run_pile_t piles_out[OUT_MAX];
    double assigned[OUT_MAX];
    bool write[OUT_MAX];
    double value[OUT_MAX];
    double remaining;
    uint32_t idle;
    bool no_weight;
} hub_out_t;

static iems_ev_hub_pile_in_t in_make(void) {
    iems_ev_hub_pile_in_t in = {0};
    in.enumerated = true;
    in.read_ok = true;
    in.online = true;
    in.charger_type = 1;
    return in;
}

static void fill_pile_sentinel(iems_ev_run_pile_t *pile) {
    *pile = (iems_ev_run_pile_t){.valid = true,
                                 .offline = true,
                                 .need_kw = 11.0,
                                 .rated_kw = 12.0,
                                 .min_kw = 13.0,
                                 .real_power_kw = 14.0,
                                 .offline_power_kw = 15.0,
                                 .charge_time_a_s = 16,
                                 .charge_time_b_s = 17};
}

static void out_fill(hub_out_t *out) {
    for (size_t i = 0; i < OUT_MAX; i++) {
        fill_pile_sentinel(&out->piles_out[i]);
        out->assigned[i] = -1.0;
        out->write[i] = true;
        out->value[i] = -1.0;
    }
    out->remaining = -1.0;
    out->idle = 99;
    out->no_weight = true;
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

static void assert_close_msg(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

static void print_out(const char *tag, const iems_ev_hub_pile_in_t *piles, size_t count,
                      iems_ev_plan_strategy_t strategy, double limit, bool control,
                      const hub_out_t *out) {
    printf("%s limit=%.6g strategy=%s control=%d count=%zu\n", tag, limit, strategy_name(strategy),
           (int)control, count);
    for (size_t i = 0; i < count; i++) {
        printf(
            "  pile[%zu] enum=%d read_ok=%d online=%d type=%d -> valid=%d offline=%d "
            "need=%.6g rated=%.6g min=%.6g real=%.6g offline_power=%.6g ta=%lld tb=%lld\n",
            i, (int)piles[i].enumerated, (int)piles[i].read_ok, (int)piles[i].online,
            piles[i].charger_type, (int)out->piles_out[i].valid, (int)out->piles_out[i].offline,
            out->piles_out[i].need_kw, out->piles_out[i].rated_kw, out->piles_out[i].min_kw,
            out->piles_out[i].real_power_kw, out->piles_out[i].offline_power_kw,
            (long long)out->piles_out[i].charge_time_a_s,
            (long long)out->piles_out[i].charge_time_b_s);
        printf("  plan[%zu] assigned=%.6g write=%d value=%.6g\n", i, out->assigned[i],
               (int)out->write[i], out->value[i]);
    }
    printf("  remaining=%.6g idle=%u no_weight=%d\n", out->remaining, out->idle,
           (int)out->no_weight);
}

static void io_init(iems_ev_hub_io_t *io, const iems_ev_hub_pile_in_t *piles, size_t count,
                    iems_ev_plan_strategy_t strategy, double limit, bool control, hub_out_t *out) {
    memset(io, 0, sizeof(*io));
    io->limit_kw = limit;
    io->strategy = strategy;
    io->control_enabled = control;
    io->piles = piles;
    io->count = count;
    io->piles_out = out->piles_out;
    io->assigned_kw = out->assigned;
    io->write = out->write;
    io->value_kw = out->value;
    io->remaining_kw = &out->remaining;
    io->idle_count = &out->idle;
    io->no_weight = &out->no_weight;
}

static iems_ev_hub_status_t call_hub_quiet(const iems_ev_hub_pile_in_t *piles, size_t count,
                                           iems_ev_plan_strategy_t strategy, double limit,
                                           bool control, hub_out_t *out) {
    out_fill(out);
    iems_ev_hub_io_t io;
    io_init(&io, piles, count, strategy, limit, control, out);
    return iems_ev_hub_step(&io);
}

static iems_ev_hub_status_t call_hub(const char *tag, const iems_ev_hub_pile_in_t *piles,
                                     size_t count, iems_ev_plan_strategy_t strategy, double limit,
                                     bool control, hub_out_t *out) {
    const iems_ev_hub_status_t status = call_hub_quiet(piles, count, strategy, limit, control, out);
    printf("%s status=%d\n", tag, (int)status);
    print_out(tag, piles, count, strategy, limit, control, out);
    return status;
}

static void assert_pile(const iems_ev_run_pile_t *pile, bool valid, bool offline, double need,
                        double rated, double min, double real, double offline_power, int64_t ta,
                        int64_t tb, const char *what) {
    assert_int_equal(pile->valid, valid);
    assert_int_equal(pile->offline, offline);
    assert_close_msg(pile->need_kw, need, what);
    assert_close_msg(pile->rated_kw, rated, what);
    assert_close_msg(pile->min_kw, min, what);
    assert_close_msg(pile->real_power_kw, real, what);
    assert_close_msg(pile->offline_power_kw, offline_power, what);
    assert_int_equal(pile->charge_time_a_s, ta);
    assert_int_equal(pile->charge_time_b_s, tb);
}

static void assert_zero_outputs(const hub_out_t *out, size_t count, const char *what) {
    const iems_ev_run_pile_t zero = {0};
    for (size_t i = 0; i < count; i++) {
        assert_memory_equal(&out->piles_out[i], &zero, sizeof(zero));
        assert_close_msg(out->assigned[i], 0.0, what);
        assert_false(out->write[i]);
        assert_close_msg(out->value[i], 0.0, what);
    }
    assert_close_msg(out->remaining, 0.0, what);
    assert_int_equal(out->idle, 0u);
    assert_false(out->no_weight);
}

static bool pile_equal(const iems_ev_run_pile_t *a, const iems_ev_run_pile_t *b);

static bool out_equal(const hub_out_t *a, const hub_out_t *b, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (!pile_equal(&a->piles_out[i], &b->piles_out[i]) || a->assigned[i] != b->assigned[i] ||
            a->write[i] != b->write[i] || a->value[i] != b->value[i]) {
            return false;
        }
    }
    return a->remaining == b->remaining && a->idle == b->idle && a->no_weight == b->no_weight;
}

/* ---------------------------------------------------------------- A1 */

static iems_ev_hub_pile_in_t run_a1_pile(double set_kw, int32_t sec_a) {
    iems_ev_hub_pile_in_t in = in_make();
    in.charger_type = 6;
    in.rated_present = true;
    in.rated_power_kw = 5.0;
    in.min_present = true;
    in.min_set_power_kw = 2.0;
    in.set_power_present = true;
    in.set_power_kw = set_kw;
    in.power_adjust_raw = 0x8000; /* adjust 0 */
    in.real_power_kw = 5.0;
    in.charge_sec_a = sec_a;
    return in;
}

static void test_a1_fcfs_chain(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t piles[4];
    piles[0] = run_a1_pile(10.0, 20);
    piles[1] = run_a1_pile(10.0, 10);
    piles[2] = in_make();
    piles[2].read_ok = false;
    piles[2].offline_power_present = true;
    piles[2].offline_power_kw = 3.0;
    piles[3] = in_make();
    piles[3].enumerated = false;

    const iems_ev_hub_pile_in_t before[4] = {piles[0], piles[1], piles[2], piles[3]};
    hub_out_t out;
    assert_int_equal(call_hub("A1", piles, 4, IEMS_EV_PLAN_FCFS, 100.0, true, &out),
                     IEMS_EV_HUB_OK);

    assert_pile(&out.piles_out[0], true, false, 10.0, 5.0, 2.0, 5.0, 0.0, 20, 0, "A1 pile0");
    assert_pile(&out.piles_out[1], true, false, 10.0, 5.0, 2.0, 5.0, 0.0, 10, 0, "A1 pile1");
    assert_pile(&out.piles_out[2], true, true, 0.0, 0.0, 0.0, 0.0, 3.0, 0, 0, "A1 pile2");
    assert_pile(&out.piles_out[3], false, false, 0.0, 0.0, 0.0, 0.0, 0.0, 0, 0, "A1 pile3");

    assert_close_msg(out.assigned[0], 10.0, "A1 assigned0");
    assert_close_msg(out.assigned[1], 10.0, "A1 assigned1");
    assert_close_msg(out.assigned[2], 0.0, "A1 offline assigned");
    assert_close_msg(out.assigned[3], 0.0, "A1 invalid assigned");
    assert_close_msg(out.remaining, 77.0, "A1 remaining 100 - 3 - 20");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);
    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 10.0, "A1 value0");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 10.0, "A1 value1");
    assert_true(out.write[2]);
    assert_close_msg(out.value[2], 3.0, "A1 offline value");
    assert_false(out.write[3]);
    assert_close_msg(out.value[3], 0.0, "A1 invalid not written");
    assert_memory_equal(before, piles, sizeof(before));
}

static void test_a1b_1160_power_adjust(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t in = in_make();
    in.charger_type = 1160; /* rated table -> 160 */
    in.min_present = true;
    in.min_set_power_kw = 2.0;
    in.set_power_present = true;
    in.set_power_kw = 20.0;
    in.power_adjust_raw = 0x7801; /* (120 - 128) * 1 = -8, need 12 */
    in.real_power_kw = 5.0;
    in.charge_sec_a = 20;

    hub_out_t out;
    assert_int_equal(call_hub("A1b", &in, 1, IEMS_EV_PLAN_FCFS, 100.0, true, &out), IEMS_EV_HUB_OK);
    assert_pile(&out.piles_out[0], true, false, 12.0, 160.0, 2.0, 5.0, 0.0, 20, 0, "A1b pile");
    assert_close_msg(out.assigned[0], 12.0, "A1b assigned follows need");
    assert_close_msg(out.value[0], 12.0, "A1b value follows assigned");
    assert_close_msg(out.remaining, 88.0, "A1b remaining 100 - 12");
    assert_true(out.write[0]);
}

/* ---------------------------------------------------------------- A2 */

static void test_a2_avg_weight_order_chain(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t piles[2];
    piles[0] = in_make();
    piles[0].charger_type = 6;
    piles[0].rated_present = true;
    piles[0].rated_power_kw = 50.0;
    piles[0].min_present = true;
    piles[0].min_set_power_kw = 5.0;
    piles[0].set_power_present = true;
    piles[0].set_power_kw = 50.0;
    piles[0].power_adjust_raw = 0x8000;
    piles[0].real_power_kw = 10.0;
    piles[0].charge_sec_a = 10;
    piles[0].charge_sec_b = 10;
    piles[1] = in_make();
    piles[1].charger_type = 6;
    piles[1].rated_present = true;
    piles[1].rated_power_kw = 10.0;
    piles[1].min_present = true;
    piles[1].min_set_power_kw = 5.0;
    piles[1].set_power_present = true;
    piles[1].set_power_kw = 5.0;
    piles[1].power_adjust_raw = 0x8000;
    piles[1].real_power_kw = 10.0;
    piles[1].charge_sec_a = 30;
    piles[1].charge_sec_b = 30;

    hub_out_t out;
    assert_int_equal(call_hub("A2", piles, 2, IEMS_EV_PLAN_AVG, 6.0, true, &out), IEMS_EV_HUB_OK);
    assert_pile(&out.piles_out[0], true, false, 50.0, 50.0, 5.0, 10.0, 0.0, 10, 10, "A2 pile0");
    assert_pile(&out.piles_out[1], true, false, 5.0, 10.0, 5.0, 10.0, 0.0, 30, 30, "A2 pile1");
    assert_close_msg(out.assigned[0], 5.0, "A2 AVG weight order pile0");
    assert_close_msg(out.assigned[1], 0.0, "A2 AVG weight order pile1");
    assert_close_msg(out.remaining, 1.0, "A2 remaining");
    assert_true(out.write[0]);
    assert_true(out.write[1]);
    assert_close_msg(out.value[0], 5.0, "A2 value0");
    assert_close_msg(out.value[1], 0.0, "A2 value1");
    assert_int_equal(out.idle, 0u);
    assert_false(out.no_weight);
}

/* ---------------------------------------------------------------- A3 */

static iems_ev_hub_pile_in_t negative_need_pile(void) {
    iems_ev_hub_pile_in_t in = in_make();
    in.charger_type = 6;
    in.rated_present = true;
    in.rated_power_kw = 60.0;
    in.min_present = true;
    in.min_set_power_kw = 1.0;
    in.power_adjust_raw = 0x7801; /* need -8, SET_POWER absent */
    in.real_power_kw = 10.0;
    in.charge_sec_a = 10;
    in.charge_sec_b = 10;
    return in;
}

static void test_a3_negative_need_and_limit(void **state) {
    (void)state;
    const iems_ev_hub_pile_in_t in = negative_need_pile();

    hub_out_t out;
    assert_int_equal(call_hub("A3 min-fill", &in, 1, IEMS_EV_PLAN_FCFS, 5.0, true, &out),
                     IEMS_EV_HUB_OK);
    assert_close_msg(out.piles_out[0].need_kw, -8.0, "A3 assembled negative need");
    assert_close_msg(out.assigned[0], 1.0, "A3 negative need min fill");
    assert_close_msg(out.value[0], 1.0, "A3 value is min fill");
    assert_close_msg(out.remaining, 4.0, "A3 remaining");
    assert_true(out.write[0]);

    assert_int_equal(call_hub("A3 neg-limit ctrl-on", &in, 1, IEMS_EV_PLAN_FCFS, -20.0, true, &out),
                     IEMS_EV_HUB_OK);
    assert_close_msg(out.assigned[0], 0.0, "A3 ctrl-on neg limit assigned");
    assert_close_msg(out.value[0], 0.0, "A3 ctrl-on neg limit value");
    assert_close_msg(out.remaining, 0.0, "A3 ctrl-on neg limit remaining");
    assert_true(out.write[0]);

    assert_int_equal(
        call_hub("A3 neg-limit ctrl-off", &in, 1, IEMS_EV_PLAN_FCFS, -20.0, false, &out),
        IEMS_EV_HUB_OK);
    assert_close_msg(out.assigned[0], 60.0, "A3 ctrl-off rated surface");
    assert_close_msg(out.value[0], 60.0, "A3 ctrl-off value rated");
    assert_close_msg(out.remaining, 0.0, "A3 ctrl-off remaining");
    assert_true(out.write[0]);
}

/* ---------------------------------------------------------------- A4 */

static void test_a4_bad_config_atomicity(void **state) {
    (void)state;

    iems_ev_hub_pile_in_t bad = in_make();
    bad.charger_type = 6;
    bad.rated_present = true;
    bad.rated_power_kw = NAN;
    const iems_ev_hub_pile_in_t bad_before = bad;
    hub_out_t out;
    assert_int_equal(call_hub("A4 piles reject", &bad, 1, IEMS_EV_PLAN_FCFS, 100.0, true, &out),
                     IEMS_EV_HUB_BAD_CONFIG);
    assert_zero_outputs(&out, 1, "A4 piles reject");
    assert_memory_equal(&bad, &bad_before, sizeof(bad));

    iems_ev_hub_pile_in_t good = in_make();
    good.charger_type = 6;
    good.rated_present = true;
    good.rated_power_kw = 60.0;
    good.min_present = true;
    good.min_set_power_kw = 5.0;
    good.set_power_present = true;
    good.set_power_kw = 10.0;
    good.power_adjust_raw = 0x8000;
    good.real_power_kw = 5.0;
    good.charge_sec_a = 10;
    good.charge_sec_b = 10;
    const iems_ev_hub_pile_in_t good_before = good;
    assert_int_equal(
        call_hub("A4 run reject", &good, 1, (iems_ev_plan_strategy_t)7, 100.0, true, &out),
        IEMS_EV_HUB_BAD_CONFIG);
    /* piles_out had been assembled by the piles stage; the run rejection must
     * clear it too. */
    assert_zero_outputs(&out, 1, "A4 run reject");
    assert_memory_equal(&good, &good_before, sizeof(good));

    printf("A4 NULL io -> BAD_CONFIG\n");
    assert_int_equal(iems_ev_hub_step(NULL), IEMS_EV_HUB_BAD_CONFIG);

    iems_ev_hub_pile_in_t pile = in_make();
    iems_ev_hub_io_t io;
    out_fill(&out);
    io_init(&io, &pile, 1, IEMS_EV_PLAN_FCFS, 100.0, true, &out);
    io.piles = NULL;
    assert_int_equal(iems_ev_hub_step(&io), IEMS_EV_HUB_BAD_CONFIG);
    assert_zero_outputs(&out, 1, "A4 NULL piles");

    out_fill(&out);
    io_init(&io, &pile, 1, IEMS_EV_PLAN_FCFS, 100.0, true, &out);
    io.piles_out = NULL;
    assert_int_equal(iems_ev_hub_step(&io), IEMS_EV_HUB_BAD_CONFIG);
    assert_close_msg(out.assigned[0], 0.0, "A4 NULL piles_out assigned");
    assert_false(out.write[0]);
    assert_close_msg(out.value[0], 0.0, "A4 NULL piles_out value");
    assert_close_msg(out.remaining, 0.0, "A4 NULL piles_out remaining");

    out_fill(&out);
    io_init(&io, &pile, 1, IEMS_EV_PLAN_FCFS, 100.0, true, &out);
    io.assigned_kw = NULL;
    assert_int_equal(iems_ev_hub_step(&io), IEMS_EV_HUB_BAD_CONFIG);
    assert_false(out.piles_out[0].valid);
    assert_false(out.write[0]);
    assert_close_msg(out.value[0], 0.0, "A4 NULL assigned value");

    iems_ev_hub_pile_in_t many[OUT_MAX];
    for (size_t i = 0; i < OUT_MAX; i++) many[i] = in_make();
    assert_int_equal(call_hub("A4 count MAX+1", many, OUT_MAX, IEMS_EV_PLAN_FCFS, 100.0, true,
                              &out),
                     IEMS_EV_HUB_BAD_CONFIG);
    assert_zero_outputs(&out, MAX_PILES, "A4 count MAX+1 bounded zeroing");
    assert_true(out.piles_out[MAX_PILES].valid);
    assert_close_msg(out.assigned[MAX_PILES], -1.0, "A4 count MAX+1 tail untouched");
    assert_true(out.write[MAX_PILES]);
    assert_close_msg(out.value[MAX_PILES], -1.0, "A4 count MAX+1 tail value untouched");
}

/* ---------------------------------------------------------------- A5 */

static void test_a5_control_off_and_follow_need(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t piles[3];
    piles[0] = in_make();
    piles[0].charger_type = 6;
    piles[0].rated_present = true;
    piles[0].rated_power_kw = 60.0;
    piles[0].min_present = true;
    piles[0].min_set_power_kw = 5.0;
    piles[0].set_power_present = true;
    piles[0].set_power_kw = 10.0;
    piles[0].power_adjust_raw = 0x8000;
    piles[0].real_power_kw = 5.0;
    piles[0].charge_sec_a = 10;
    piles[1] = in_make();
    piles[1].read_ok = false;
    piles[1].offline_power_present = true;
    piles[1].offline_power_kw = 3.0;
    piles[2] = in_make();
    piles[2].enumerated = false;

    const iems_ev_plan_strategy_t strategies[3] = {IEMS_EV_PLAN_FCFS, IEMS_EV_PLAN_AVG,
                                                   IEMS_EV_PLAN_FOLLOW_NEED};
    for (size_t s = 0; s < 3; s++) {
        hub_out_t out;
        assert_int_equal(call_hub("A5 ctrl-off", piles, 3, strategies[s], 100.0, false, &out),
                         IEMS_EV_HUB_OK);
        assert_close_msg(out.assigned[0], 60.0, "A5 ctrl-off online assigned is rated");
        assert_close_msg(out.value[0], 60.0, "A5 ctrl-off online value is rated");
        assert_true(out.write[0]);
        assert_close_msg(out.assigned[1], 0.0, "A5 ctrl-off offline assigned");
        assert_close_msg(out.value[1], 3.0, "A5 ctrl-off offline value");
        assert_true(out.write[1]);
        assert_false(out.write[2]);
        assert_close_msg(out.value[2], 0.0, "A5 ctrl-off invalid not written");
        assert_close_msg(out.remaining, 37.0, "A5 ctrl-off remaining");
        assert_int_equal(out.idle, 0u);
        assert_false(out.no_weight);
    }

    hub_out_t out;
    assert_int_equal(
        call_hub("A5 ctrl-on FOLLOW_NEED", piles, 3, IEMS_EV_PLAN_FOLLOW_NEED, 100.0, true, &out),
        IEMS_EV_HUB_OK);
    assert_close_msg(out.assigned[0], 60.0, "A5 FOLLOW_NEED online assigned");
    assert_close_msg(out.value[0], 60.0, "A5 FOLLOW_NEED online value");
    assert_true(out.write[0]);
    assert_false(out.write[1]);
    assert_close_msg(out.value[1], 0.0, "A5 FOLLOW_NEED clears offline write");
    assert_close_msg(out.remaining, 37.0, "A5 FOLLOW_NEED remaining");
}

/* ---------------------------------------------------------------- A6 */

static void test_a6_phase_owner_and_purity(void **state) {
    (void)state;
    /* The public struct has no phase config/state: the caller passes the limit
     * the group EV slot or coordinator already decided. */
    iems_ev_hub_pile_in_t piles[4];
    piles[0] = run_a1_pile(10.0, 20);
    piles[1] = run_a1_pile(10.0, 10);
    piles[2] = in_make();
    piles[2].read_ok = false;
    piles[2].offline_power_present = true;
    piles[2].offline_power_kw = 3.0;
    piles[3] = in_make();
    piles[3].enumerated = false;
    const iems_ev_hub_pile_in_t before[4] = {piles[0], piles[1], piles[2], piles[3]};

    hub_out_t first;
    hub_out_t again;
    assert_int_equal(call_hub_quiet(piles, 4, IEMS_EV_PLAN_FCFS, 100.0, true, &first),
                     IEMS_EV_HUB_OK);
    assert_int_equal(call_hub_quiet(piles, 4, IEMS_EV_PLAN_FCFS, 100.0, true, &again),
                     IEMS_EV_HUB_OK);
    assert_true(out_equal(&first, &again, 4));
    assert_memory_equal(before, piles, sizeof(before));

    /* count 0 with a NULL piles_out is OK: there is no table to assemble and
     * run still reports the summary. */
    iems_ev_hub_pile_in_t dummy = in_make();
    double assigned[1] = {-1.0};
    bool write[1] = {true};
    double value[1] = {-1.0};
    double remaining = -1.0;
    uint32_t idle = 99;
    bool no_weight = true;
    iems_ev_hub_io_t io = {0};
    io.limit_kw = 100.0;
    io.strategy = IEMS_EV_PLAN_FCFS;
    io.control_enabled = true;
    io.piles = &dummy;
    io.count = 0;
    io.piles_out = NULL;
    io.assigned_kw = assigned;
    io.write = write;
    io.value_kw = value;
    io.remaining_kw = &remaining;
    io.idle_count = &idle;
    io.no_weight = &no_weight;
    printf("A6 empty table with NULL piles_out -> OK\n");
    assert_int_equal(iems_ev_hub_step(&io), IEMS_EV_HUB_OK);
    assert_close_msg(assigned[0], -1.0, "A6 empty table writes nothing");
    assert_true(write[0]);
    assert_close_msg(value[0], -1.0, "A6 empty table value untouched");
    assert_close_msg(remaining, 100.0, "A6 empty table remaining = limit");
    assert_int_equal(idle, 0u);
    assert_false(no_weight);
}

/* Ticket A6 of EV-fix-1: garbage on a non-participating slot must not turn the
 * whole tick into BAD_CONFIG. The online pile gets its 10, the offline pile
 * reports its configured 3, and the remainder is 100 - 3 - 10 = 87. */
static void test_a8_offline_garbage_not_fatal(void **state) {
    (void)state;
    iems_ev_hub_pile_in_t piles[2] = {in_make(), in_make()};
    piles[0].set_power_present = true;
    piles[0].set_power_kw = 10.0;
    piles[0].min_present = true;
    piles[0].min_set_power_kw = 1.0;
    piles[0].real_power_kw = 5.0;
    piles[1].charger_type = 6;
    piles[1].online = false;
    piles[1].offline_power_present = true;
    piles[1].offline_power_kw = 3.0;
    piles[1].rated_present = true;
    piles[1].rated_power_kw = NAN;

    hub_out_t out;
    assert_int_equal(call_hub("A8 offline garbage", piles, 2, IEMS_EV_PLAN_FCFS, 100.0, true, &out),
                     IEMS_EV_HUB_OK);
    assert_close_msg(out.assigned[0], 10.0, "A8 online assigned");
    assert_true(out.write[0]);
    assert_close_msg(out.value[0], 10.0, "A8 online value");
    assert_close_msg(out.assigned[1], 0.0, "A8 offline assigned");
    assert_true(out.write[1]);
    assert_close_msg(out.value[1], 3.0, "A8 offline value");
    assert_close_msg(out.remaining, 87.0, "A8 remaining");
}

/* ---------------------------------------------------------------- A7 */

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static uint64_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ULL;
}

static int32_t rand_type(void) {
    static const int32_t types[] = {-1, 0, 1, 2, 6, 999, 1001, 1160, 1240, 2240};
    return types[rng_next() % (sizeof(types) / sizeof(types[0]))];
}

static double rand_kw(void) {
    static const double values[] = {0.0,  0.5,  1.0,  2.0,   5.0,      10.0,
                                    20.0, 50.0, 60.0, 100.0, 160.0,    240.0,
                                    -1.0, -8.0, 1e6,  NAN,   INFINITY, -INFINITY};
    return values[rng_next() % (sizeof(values) / sizeof(values[0]))];
}

static int64_t rand_time(void) {
    static const int64_t values[] = {0, 1, 10, 20, 30, 100, -1};
    return values[rng_next() % (sizeof(values) / sizeof(values[0]))];
}

static double rand_limit(void) {
    static const double values[] = {0.0,   0.5,    1.0,   5.0, 6.0,     20.0,
                                    100.0, 1000.0, -20.0, NAN, INFINITY};
    return values[rng_next() % (sizeof(values) / sizeof(values[0]))];
}

static void generate_case(iems_ev_hub_pile_in_t *piles, size_t *count,
                          iems_ev_plan_strategy_t *strategy, bool *control, double *limit_kw) {
    static const size_t shapes[] = {0, 1, 2, 3, MAX_PILES};
    *count = shapes[rng_next() % (sizeof(shapes) / sizeof(shapes[0]))];
    *strategy = (iems_ev_plan_strategy_t)(rng_next() % 4);
    *control = (rng_next() & 1u) != 0u;
    *limit_kw = rand_limit();
    for (size_t i = 0; i < *count; i++) {
        iems_ev_hub_pile_in_t in = in_make();
        in.enumerated = (rng_next() % 10u) != 0u;
        in.read_ok = (rng_next() & 1u) != 0u;
        in.online = (rng_next() & 1u) != 0u;
        in.real_power_kw = rand_kw();
        in.charger_type = rand_type();
        in.rated_present = (rng_next() & 1u) != 0u;
        in.rated_power_kw = rand_kw();
        in.min_present = (rng_next() & 1u) != 0u;
        in.min_set_power_kw = rand_kw();
        in.offline_power_present = (rng_next() & 1u) != 0u;
        in.offline_power_kw = rand_kw();
        in.power_adjust_raw = (int32_t)(uint32_t)rng_next();
        in.set_power_present = (rng_next() & 1u) != 0u;
        in.set_power_kw = rand_kw();
        in.charge_min_a = (int32_t)(rng_next() % 600u);
        in.charge_sec_a = (int32_t)rand_time();
        in.charge_min_b = (int32_t)(rng_next() % 600u);
        in.charge_sec_b = (int32_t)rand_time();
        piles[i] = in;
    }
}

static bool pile_equal(const iems_ev_run_pile_t *a, const iems_ev_run_pile_t *b) {
    return a->valid == b->valid && a->offline == b->offline && a->need_kw == b->need_kw &&
           a->rated_kw == b->rated_kw && a->min_kw == b->min_kw &&
           a->real_power_kw == b->real_power_kw && a->offline_power_kw == b->offline_power_kw &&
           a->charge_time_a_s == b->charge_time_a_s && a->charge_time_b_s == b->charge_time_b_s;
}

/* The independent oracle: the two documented steps in order, with their own
 * sentinel buffers. It reports which stage failed; the caller checks the
 * all-or-nothing zeroing against the contract. */
static iems_ev_hub_status_t direct_composition(const iems_ev_hub_pile_in_t *piles, size_t count,
                                               iems_ev_plan_strategy_t strategy, double limit_kw,
                                               bool control, hub_out_t *ref) {
    out_fill(ref);
    iems_ev_hub_piles_io_t build = {0};
    build.piles = piles;
    build.count = count;
    build.out = ref->piles_out;
    if (iems_ev_hub_piles_build(&build) != IEMS_EV_HUB_PILES_OK) return IEMS_EV_HUB_BAD_CONFIG;

    iems_ev_run_io_t run = {0};
    run.strategy = strategy;
    run.piles = ref->piles_out;
    run.count = count;
    run.limit_kw = limit_kw;
    run.control_enabled = control;
    run.assigned_kw = ref->assigned;
    run.write = ref->write;
    run.value_kw = ref->value;
    run.remaining_kw = &ref->remaining;
    run.idle_count = &ref->idle;
    run.no_weight = &ref->no_weight;
    if (iems_ev_alloc_run(&run) != IEMS_EV_RUN_OK) return IEMS_EV_HUB_BAD_CONFIG;
    return IEMS_EV_HUB_OK;
}

static unsigned property_case(unsigned iter) {
    iems_ev_hub_pile_in_t piles[OUT_MAX];
    memset(piles, 0, sizeof(piles));
    size_t count = 0;
    iems_ev_plan_strategy_t strategy = IEMS_EV_PLAN_FCFS;
    bool control = false;
    double limit_kw = 0.0;
    generate_case(piles, &count, &strategy, &control, &limit_kw);

    iems_ev_hub_pile_in_t before[OUT_MAX];
    memcpy(before, piles, count * sizeof(before[0]));

    hub_out_t first;
    hub_out_t again;
    const iems_ev_hub_status_t status =
        call_hub_quiet(piles, count, strategy, limit_kw, control, &first);
    const iems_ev_hub_status_t status_again =
        call_hub_quiet(piles, count, strategy, limit_kw, control, &again);

    hub_out_t ref;
    const iems_ev_hub_status_t expected =
        direct_composition(piles, count, strategy, limit_kw, control, &ref);

    unsigned violations = 0;
    const char *why = "";
    const size_t bounded = count < MAX_PILES ? count : MAX_PILES;

    if (status != expected || status_again != expected) {
        violations++;
        why = "status differs from direct composition";
    }
    if (expected == IEMS_EV_HUB_OK) {
        for (size_t i = 0; i < count; i++) {
            if (!pile_equal(&first.piles_out[i], &ref.piles_out[i])) {
                violations++;
                why = "piles_out differs from direct build";
            }
            if (first.assigned[i] != ref.assigned[i] || first.write[i] != ref.write[i] ||
                first.value[i] != ref.value[i]) {
                violations++;
                why = "plan differs from direct run";
            }
        }
        if (first.remaining != ref.remaining || first.idle != ref.idle ||
            first.no_weight != ref.no_weight) {
            violations++;
            why = "summary differs from direct run";
        }
    } else {
        for (size_t i = 0; i < bounded; i++) {
            const iems_ev_run_pile_t zero = {0};
            if (memcmp(&first.piles_out[i], &zero, sizeof(zero)) != 0 || first.assigned[i] != 0.0 ||
                first.write[i] || first.value[i] != 0.0) {
                violations++;
                why = "BAD_CONFIG outputs not zeroed";
            }
        }
        if (first.remaining != 0.0 || first.idle != 0u || first.no_weight) {
            violations++;
            why = "BAD_CONFIG summary not zeroed";
        }
    }
    if (!out_equal(&first, &again, count)) {
        violations++;
        why = "not deterministic";
    }
    for (size_t i = bounded; i < OUT_MAX; i++) {
        const iems_ev_run_pile_t sentinel = {.valid = true,
                                             .offline = true,
                                             .need_kw = 11.0,
                                             .rated_kw = 12.0,
                                             .min_kw = 13.0,
                                             .real_power_kw = 14.0,
                                             .offline_power_kw = 15.0,
                                             .charge_time_a_s = 16,
                                             .charge_time_b_s = 17};
        if (!pile_equal(&first.piles_out[i], &sentinel) || first.assigned[i] != -1.0 ||
            !first.write[i] || first.value[i] != -1.0) {
            violations++;
            why = "wrote past min(count, IEMS_EV_MAX_PILES)";
        }
    }
    if (memcmp(before, piles, count * sizeof(before[0])) != 0) {
        violations++;
        why = "input samples modified";
    }
    static unsigned printed = 0;
    if (violations > 0 && printed < 5) {
        printed++;
        printf(
            "property iter=%u count=%zu limit=%.6g strategy=%s control=%d status=%d/%d/%d "
            "violations=%u %s\n",
            iter, count, limit_kw, strategy_name(strategy), (int)control, (int)status,
            (int)status_again, (int)expected, violations, why);
        for (size_t i = 0; i < count && i < 3; i++) {
            printf(
                "  in[%zu] enum=%d read_ok=%d online=%d type=%d -> out valid=%d offline=%d "
                "need=%.6g rated=%.6g min=%.6g real=%.6g\n",
                i, (int)piles[i].enumerated, (int)piles[i].read_ok, (int)piles[i].online,
                piles[i].charger_type, (int)first.piles_out[i].valid,
                (int)first.piles_out[i].offline, first.piles_out[i].need_kw,
                first.piles_out[i].rated_kw, first.piles_out[i].min_kw,
                first.piles_out[i].real_power_kw);
        }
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
    printf("A7 property cases=%d failing_cases=%u violations=%u\n", PROPERTY_CASES, failing_cases,
           failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_fcfs_chain),
        cmocka_unit_test(test_a1b_1160_power_adjust),
        cmocka_unit_test(test_a2_avg_weight_order_chain),
        cmocka_unit_test(test_a3_negative_need_and_limit),
        cmocka_unit_test(test_a4_bad_config_atomicity),
        cmocka_unit_test(test_a5_control_off_and_follow_need),
        cmocka_unit_test(test_a6_phase_owner_and_purity),
        cmocka_unit_test(test_a8_offline_garbage_not_fatal),
        cmocka_unit_test(test_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
