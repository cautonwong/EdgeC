/**
 * @file test_iems_bess_expansion_state.c
 * @brief P5-03c behavior tests for the pure BESS expansion activation machine.
 *
 * Expected values come from the ticket five-column spec and v3
 * src/ems/strategy/strategy_chargingpile.c:354-388, :403-497, never from a run
 * of the implementation:
 *   A2 discharge: pcs 1.0 promotes active before the switch; grid 10 >= end 5
 *       leaves trigger clear, so the next tick keeps active.
 *   A3 entry: |10| >= target 10, idle mode; t=1000 latches, 2999-1000=1999 is
 *       short, 3000-1000=2000 fires. Charging mode fails the condition.
 *   A4 exit: grid 4.9 < end 5 and |pcs| <= 0.5; t=1000 latches,
 *       30999-1000=29999 keeps active, 31000-1000=30000 deactivates. grid ==
 *       end does not latch. Ticket A1/A2: the exit arm reads the raw sample
 *       (v3:457 IS_IDLE_), so pcs 1.0 does not latch and an idle sample
 *       latches at once even while the stabilized mode is DISCHARGING.
 *   A5 mode: pending CHARGING at t=0 reports IDLE until 2000-0=2000; a switch
 *       back to idle at t=2500 reports IDLE only at 4500-2500=2000.
 *   A6 boundaries: the +-0.5 comparisons are strict; |grid| == target and
 *       grid == end are tested at the equality.
 *   A7 property: 10k random states and inputs, including backwards clocks,
 *       against the ticket rules written independently below.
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

#include "iems_bess_expansion_state.h"

#define PROPERTY_CASES 10000u
#define PROP_STEPS 16u

static const char *mode_name(iems_bess_mode_t mode) {
    switch (mode) {
        case IEMS_BESS_MODE_IDLE:
            return "IDLE";
        case IEMS_BESS_MODE_CHARGING:
            return "CHARGING";
        case IEMS_BESS_MODE_DISCHARGING:
            return "DISCHARGING";
        default:
            return "?";
    }
}

static iems_bess_expansion_in_t mk(bool enable, double grid, double pcs, double target, double end,
                                   uint64_t now) {
    return (iems_bess_expansion_in_t){.enable = enable,
                                      .grid_power_kw = grid,
                                      .pcs_power_kw = pcs,
                                      .target_kw = target,
                                      .end_kw = end,
                                      .now_ms = now};
}

static iems_bess_expansion_status_t step_logged(const char *tag, iems_bess_expansion_state_t *st,
                                                const iems_bess_expansion_in_t *in,
                                                iems_bess_expansion_out_t *out) {
    printf("  %s in enable=%d grid=%.6g pcs=%.6g target=%.6g end=%.6g now=%llu\n", tag,
           (int)in->enable, in->grid_power_kw, in->pcs_power_kw, in->target_kw, in->end_kw,
           (unsigned long long)in->now_ms);
    printf(
        "    prev active=%d mode=%s pending=%s trigger=%d trigger_ms=%llu mode_trigger_ms=%llu\n",
        (int)st->active, mode_name(st->mode), mode_name(st->pending_mode), (int)st->trigger,
        (unsigned long long)st->trigger_ms, (unsigned long long)st->mode_trigger_ms);
    const iems_bess_expansion_status_t status = iems_bess_expansion_step(st, in, out);
    printf(
        "    next status=%d out active=%d mode=%s state active=%d mode=%s pending=%s "
        "trigger=%d trigger_ms=%llu mode_trigger_ms=%llu\n",
        (int)status, (int)out->active, mode_name(out->mode), (int)st->active, mode_name(st->mode),
        mode_name(st->pending_mode), (int)st->trigger, (unsigned long long)st->trigger_ms,
        (unsigned long long)st->mode_trigger_ms);
    return status;
}

static bool state_equal(const iems_bess_expansion_state_t *a,
                        const iems_bess_expansion_state_t *b) {
    return a->active == b->active && a->trigger == b->trigger && a->trigger_ms == b->trigger_ms &&
           a->mode == b->mode && a->pending_mode == b->pending_mode &&
           a->mode_trigger_ms == b->mode_trigger_ms;
}

static void assert_state_equal(const iems_bess_expansion_state_t *a,
                               const iems_bess_expansion_state_t *b, const char *what) {
    if (!state_equal(a, b)) printf("MISMATCH %s state differs\n", what);
    assert_true(state_equal(a, b));
}

static void assert_state_zero(const iems_bess_expansion_state_t *st, const char *what) {
    const iems_bess_expansion_state_t zero = {0};
    if (!state_equal(st, &zero)) printf("MISMATCH %s state not zero\n", what);
    assert_true(state_equal(st, &zero));
}

static void assert_out(const iems_bess_expansion_out_t *out, bool active, iems_bess_mode_t mode,
                       const char *what) {
    if (out->active != active || out->mode != mode) {
        printf("MISMATCH %s out active=%d mode=%s expected active=%d mode=%s\n", what,
               (int)out->active, mode_name(out->mode), (int)active, mode_name(mode));
    }
    assert_int_equal(out->active, active);
    assert_int_equal(out->mode, mode);
}

/* ---------------------------------------------------------------- A1 */

static void assert_bad_config_unchanged(iems_bess_expansion_state_t *st,
                                        iems_bess_expansion_in_t in, const char *what) {
    const iems_bess_expansion_state_t before = *st;
    iems_bess_expansion_out_t out = {.active = true, .mode = IEMS_BESS_MODE_CHARGING};
    assert_int_equal(step_logged(what, st, &in, &out), IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_state_equal(st, &before, what);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, what);
}

static void test_a1_enable_off_and_bad_config(void **state) {
    (void)state;
    iems_bess_expansion_state_t st = {.active = true,
                                      .trigger = true,
                                      .trigger_ms = 1234,
                                      .mode = IEMS_BESS_MODE_CHARGING,
                                      .pending_mode = IEMS_BESS_MODE_DISCHARGING,
                                      .mode_trigger_ms = 5678};
    iems_bess_expansion_out_t out = {.active = true, .mode = IEMS_BESS_MODE_CHARGING};
    iems_bess_expansion_in_t in = mk(false, 100.0, -2.0, 10.0, 5.0, 9000);
    assert_int_equal(step_logged("A1 enable off", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_state_zero(&st, "A1 enable off");
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A1 enable off");

    iems_bess_expansion_state_t keep = {.active = true,
                                        .trigger = true,
                                        .trigger_ms = 1234,
                                        .mode = IEMS_BESS_MODE_CHARGING,
                                        .pending_mode = IEMS_BESS_MODE_DISCHARGING,
                                        .mode_trigger_ms = 5678};
    in = mk(true, NAN, 0.0, 10.0, 5.0, 9000);
    assert_bad_config_unchanged(&keep, in, "A1 grid NaN");
    in = mk(true, 0.0, INFINITY, 10.0, 5.0, 9000);
    assert_bad_config_unchanged(&keep, in, "A1 pcs inf");
    in = mk(true, 0.0, 0.0, -INFINITY, 5.0, 9000);
    assert_bad_config_unchanged(&keep, in, "A1 target -inf");
    in = mk(true, 0.0, 0.0, 10.0, NAN, 9000);
    assert_bad_config_unchanged(&keep, in, "A1 end NaN");
    in = mk(false, NAN, 0.0, 10.0, 5.0, 9000); /* validation runs before enable */
    assert_bad_config_unchanged(&keep, in, "A1 bad config with enable off");

    const iems_bess_expansion_state_t before = keep;
    const iems_bess_expansion_in_t valid = mk(true, 0.0, 0.0, 10.0, 5.0, 9000);
    out = (iems_bess_expansion_out_t){.active = true, .mode = IEMS_BESS_MODE_CHARGING};
    assert_int_equal(iems_bess_expansion_step(NULL, &valid, &out), IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A1 null state");
    out = (iems_bess_expansion_out_t){.active = true, .mode = IEMS_BESS_MODE_CHARGING};
    assert_int_equal(iems_bess_expansion_step(&keep, NULL, &out), IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_state_equal(&keep, &before, "A1 null input");
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A1 null input");
    assert_int_equal(iems_bess_expansion_step(&keep, &valid, NULL), IEMS_BESS_EXPANSION_BAD_CONFIG);
    assert_state_equal(&keep, &before, "A1 null output");
}

/* ---------------------------------------------------------------- A2 */

static void test_a2_discharge_immediate(void **state) {
    (void)state;
    iems_bess_expansion_state_t st = {0};
    iems_bess_expansion_out_t out = {0};
    iems_bess_expansion_in_t in = mk(true, 10.0, 1.0, 20.0, 5.0, 0);
    assert_int_equal(step_logged("A2 discharge", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A2 discharge tick");
    assert_true(st.active);
    assert_false(st.trigger);

    in = mk(true, 10.0, 0.2, 20.0, 5.0, 1000);
    assert_int_equal(step_logged("A2 after discharge", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A2 idle after discharge");
    assert_true(st.active);

    /* v3:422 promotes before the switch, so this same call also runs the exit
     * arm; the raw discharge sample keeps the exit trigger clear (v3:457). */
    st = (iems_bess_expansion_state_t){0};
    in = mk(true, 0.0, 1.0, 20.0, 5.0, 1000);
    assert_int_equal(step_logged("A2 discharge with grid < end", &st, &in, &out),
                     IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A2 same-call exit arm");
    assert_false(st.trigger);
}

/* ---------------------------------------------------------------- A3 */

static void test_a3_entry_timers_and_charging_block(void **state) {
    (void)state;
    iems_bess_expansion_state_t st = {0};
    iems_bess_expansion_out_t out = {0};
    iems_bess_expansion_in_t in = mk(true, 10.0, 0.0, 10.0, 5.0, 1000);
    assert_int_equal(step_logged("A3 latch", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A3 latch");
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 1000);

    in = mk(true, 10.0, 0.0, 10.0, 5.0, 2999);
    assert_int_equal(step_logged("A3 1999 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A3 1999 ms");
    assert_true(st.trigger);

    in = mk(true, 10.0, 0.0, 10.0, 5.0, 3000);
    assert_int_equal(step_logged("A3 2000 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A3 2000 ms");
    assert_false(st.trigger);

    /* A false condition clears the latch; a later tick starts a new 2 s. */
    st = (iems_bess_expansion_state_t){0};
    in = mk(true, 10.0, 0.0, 10.0, 5.0, 1000);
    assert_int_equal(step_logged("A3 relatch start", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    in = mk(true, 0.0, 0.0, 10.0, 5.0, 2500);
    assert_int_equal(step_logged("A3 condition lost", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A3 condition lost");
    assert_false(st.trigger);
    in = mk(true, 10.0, 0.0, 10.0, 5.0, 3000);
    assert_int_equal(step_logged("A3 relatch", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 3000);
    in = mk(true, 10.0, 0.0, 10.0, 5.0, 4999);
    assert_int_equal(step_logged("A3 relatch 1999 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A3 relatch 1999 ms");
    in = mk(true, 10.0, 0.0, 10.0, 5.0, 5000);
    assert_int_equal(step_logged("A3 relatch 2000 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A3 relatch 2000 ms");

    /* Charging mode fails the entry condition and clears a latched trigger. */
    st = (iems_bess_expansion_state_t){
        .mode = IEMS_BESS_MODE_CHARGING, .pending_mode = IEMS_BESS_MODE_CHARGING, .trigger = true};
    in = mk(true, 10.0, -1.0, 10.0, 5.0, 5000);
    assert_int_equal(step_logged("A3 charging blocks", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A3 charging blocks");
    assert_false(st.trigger);

    /* Ticket A2 control: the entry arm keeps reading the stabilized mode, so
     * a raw idle sample is not enough while the reported mode is CHARGING. */
    st = (iems_bess_expansion_state_t){
        .mode = IEMS_BESS_MODE_CHARGING, .pending_mode = IEMS_BESS_MODE_CHARGING};
    in = mk(true, 10.0, 0.0, 10.0, 5.0, 5000);
    assert_int_equal(step_logged("A3 stable charging blocks", &st, &in, &out),
                     IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A3 stable charging blocks");
    assert_false(st.trigger);

    /* A backwards clock cannot fire the entry timer. */
    st = (iems_bess_expansion_state_t){.mode = IEMS_BESS_MODE_IDLE,
                                       .pending_mode = IEMS_BESS_MODE_IDLE,
                                       .trigger = true,
                                       .trigger_ms = 10000};
    in = mk(true, 10.0, 0.0, 10.0, 5.0, 5000);
    assert_int_equal(step_logged("A3 backwards entry", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A3 backwards entry");
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 10000);
}

/* ---------------------------------------------------------------- A4 */

static void test_a4_exit_timers_and_end_boundary(void **state) {
    (void)state;
    iems_bess_expansion_state_t st = {
        .active = true, .mode = IEMS_BESS_MODE_IDLE, .pending_mode = IEMS_BESS_MODE_IDLE};
    iems_bess_expansion_out_t out = {0};
    iems_bess_expansion_in_t in = mk(true, 4.9, 0.0, 10.0, 5.0, 1000);
    assert_int_equal(step_logged("A4 latch", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A4 latch");
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 1000);

    in = mk(true, 4.9, 0.0, 10.0, 5.0, 30999);
    assert_int_equal(step_logged("A4 29999 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A4 29999 ms");

    in = mk(true, 4.9, 0.0, 10.0, 5.0, 31000);
    assert_int_equal(step_logged("A4 30000 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A4 30000 ms");
    assert_false(st.trigger);

    /* grid == end is not below the end threshold, so no latch appears. */
    st = (iems_bess_expansion_state_t){
        .active = true, .mode = IEMS_BESS_MODE_IDLE, .pending_mode = IEMS_BESS_MODE_IDLE};
    in = mk(true, 5.0, 0.0, 10.0, 5.0, 1000);
    assert_int_equal(step_logged("A4 grid == end", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A4 grid == end");
    assert_false(st.trigger);
    in = mk(true, 5.0, 0.0, 10.0, 5.0, 40000);
    assert_int_equal(step_logged("A4 grid == end later", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A4 grid == end later");

    /* Ticket A1: the exit arm reads the raw PCS sample (v3:457 IS_IDLE_), so a
     * discharge sample keeps it closed even while the reported mode is IDLE. */
    st = (iems_bess_expansion_state_t){
        .active = true, .mode = IEMS_BESS_MODE_IDLE, .pending_mode = IEMS_BESS_MODE_IDLE};
    in = mk(true, 4.9, 1.0, 10.0, 5.0, 0);
    assert_int_equal(step_logged("A1 raw discharge", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A1 raw discharge");
    assert_false(st.trigger);

    st = (iems_bess_expansion_state_t){
        .active = true, .mode = IEMS_BESS_MODE_IDLE, .pending_mode = IEMS_BESS_MODE_IDLE};
    in = mk(true, 4.9, 0.0, 10.0, 5.0, 0);
    assert_int_equal(step_logged("A1 raw idle latches", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A1 raw idle latches");
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 0);

    /* Ticket A2: an idle sample latches at once even while the 2 s mode filter
     * still reports DISCHARGING; only the entry arm uses the stable mode. */
    st = (iems_bess_expansion_state_t){.active = true,
                                       .mode = IEMS_BESS_MODE_DISCHARGING,
                                       .pending_mode = IEMS_BESS_MODE_DISCHARGING};
    in = mk(true, 4.9, 0.0, 10.0, 5.0, 1000);
    assert_int_equal(step_logged("A2 raw idle latches", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_DISCHARGING, "A2 raw idle latches");
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 1000);

    /* A backwards clock cannot fire the exit timer. */
    st = (iems_bess_expansion_state_t){.active = true,
                                       .mode = IEMS_BESS_MODE_IDLE,
                                       .pending_mode = IEMS_BESS_MODE_IDLE,
                                       .trigger = true,
                                       .trigger_ms = 10000};
    in = mk(true, 4.9, 0.0, 10.0, 5.0, 5000);
    assert_int_equal(step_logged("A4 backwards exit", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, true, IEMS_BESS_MODE_IDLE, "A4 backwards exit");
    assert_true(st.trigger);
    assert_int_equal(st.trigger_ms, 10000);
}

/* ---------------------------------------------------------------- A5 */

static void test_a5_mode_stability(void **state) {
    (void)state;
    iems_bess_expansion_state_t st = {0};
    iems_bess_expansion_out_t out = {0};
    iems_bess_expansion_in_t in = mk(true, 0.0, -1.0, 10.0, 5.0, 0);
    assert_int_equal(step_logged("A5 pending", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A5 pending");
    assert_int_equal(st.pending_mode, IEMS_BESS_MODE_CHARGING);
    assert_int_equal(st.mode_trigger_ms, 0);

    in = mk(true, 0.0, -1.0, 10.0, 5.0, 1999);
    assert_int_equal(step_logged("A5 1999 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A5 1999 ms");

    in = mk(true, 0.0, -1.0, 10.0, 5.0, 2000);
    assert_int_equal(step_logged("A5 2000 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A5 2000 ms");

    in = mk(true, 0.0, 0.0, 10.0, 5.0, 2500);
    assert_int_equal(step_logged("A5 switch pending", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A5 switch pending");
    assert_int_equal(st.pending_mode, IEMS_BESS_MODE_IDLE);
    assert_int_equal(st.mode_trigger_ms, 2500);

    in = mk(true, 0.0, 0.0, 10.0, 5.0, 4499);
    assert_int_equal(step_logged("A5 back 1999 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A5 back 1999 ms");

    in = mk(true, 0.0, 0.0, 10.0, 5.0, 4500);
    assert_int_equal(step_logged("A5 back 2000 ms", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A5 back 2000 ms");

    /* A backwards clock cannot complete the pending mode change. */
    st = (iems_bess_expansion_state_t){0};
    in = mk(true, 0.0, -1.0, 10.0, 5.0, 0);
    step_logged("A5 backwards prep", &st, &in, &out);
    in = mk(true, 0.0, -1.0, 10.0, 5.0, 2000);
    step_logged("A5 backwards charging", &st, &in, &out);
    assert_int_equal(out.mode, IEMS_BESS_MODE_CHARGING);
    in = mk(true, 0.0, 0.0, 10.0, 5.0, 3000);
    step_logged("A5 backwards pending", &st, &in, &out);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A5 backwards pending");
    in = mk(true, 0.0, 0.0, 10.0, 5.0, 2500);
    assert_int_equal(step_logged("A5 backwards clock", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_CHARGING, "A5 backwards clock");
    in = mk(true, 0.0, 0.0, 10.0, 5.0, 5000);
    assert_int_equal(step_logged("A5 backwards done", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_out(&out, false, IEMS_BESS_MODE_IDLE, "A5 backwards done");
}

/* ---------------------------------------------------------------- A6 */

static void test_a6_classification_boundaries(void **state) {
    (void)state;
    const struct {
        double pcs;
        iems_bess_mode_t pending;
        bool activates;
    } cases[] = {
        {0.5, IEMS_BESS_MODE_IDLE, false},
        {0.5001, IEMS_BESS_MODE_DISCHARGING, true},
        {-0.5, IEMS_BESS_MODE_IDLE, false},
        {-0.5001, IEMS_BESS_MODE_CHARGING, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_bess_expansion_state_t st = {0};
        iems_bess_expansion_out_t out = {0};
        iems_bess_expansion_in_t in = mk(true, 0.0, cases[i].pcs, 10.0, 5.0, 0);
        assert_int_equal(step_logged("A6 pending", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
        assert_int_equal(st.pending_mode, cases[i].pending);
        assert_int_equal(st.active, cases[i].activates);
        in = mk(true, 0.0, cases[i].pcs, 10.0, 5.0, 2000);
        assert_int_equal(step_logged("A6 stable", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
        assert_int_equal(out.mode, cases[i].pending);
    }

    /* |grid| == target crosses the entry boundary for a negative grid. */
    iems_bess_expansion_state_t st = {0};
    iems_bess_expansion_out_t out = {0};
    iems_bess_expansion_in_t in = mk(true, -10.0, 0.0, 10.0, 5.0, 0);
    assert_int_equal(step_logged("A6 negative target", &st, &in, &out), IEMS_BESS_EXPANSION_OK);
    assert_true(st.trigger);
    assert_false(st.active);
}

/* ---------------------------------------------------------------- A7 */

static uint64_t next_rand(uint64_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static double rand_power(uint64_t *s) {
    return (double)(next_rand(s) % 200001u) / 1000.0 - 100.0;
}

static double rand_sample(uint64_t *s) {
    switch (next_rand(s) % 8u) {
        case 0:
            return -0.5001;
        case 1:
            return -0.5;
        case 2:
            return 0.5;
        case 3:
            return 0.5001;
        case 4:
            return 2.0;
        case 5:
            return -2.0;
        default:
            return rand_power(s);
    }
}

static void random_input(uint64_t *s, iems_bess_expansion_in_t *in) {
    in->enable = (next_rand(s) % 16u) != 0;
    in->pcs_power_kw = rand_sample(s);
    in->target_kw = 1.0 + (double)(next_rand(s) % 400u) / 10.0;
    in->end_kw = (double)(next_rand(s) % 400u) / 10.0;
    switch (next_rand(s) % 8u) {
        case 0:
            in->grid_power_kw = in->target_kw;
            break;
        case 1:
            in->grid_power_kw = -in->target_kw;
            break;
        case 2:
            in->grid_power_kw = in->end_kw;
            break;
        case 3:
            in->grid_power_kw = in->end_kw - 0.1;
            break;
        case 4:
            in->grid_power_kw = in->end_kw + 0.1;
            break;
        default:
            in->grid_power_kw = rand_power(s);
            break;
    }
    in->now_ms = next_rand(s) % 200000u;
    if (next_rand(s) % 64u == 0)
        in->grid_power_kw = NAN;
    else if (next_rand(s) % 64u == 0)
        in->target_kw = INFINITY;
}

/* Ticket rules written as a second implementation, not calling the module. */
static iems_bess_expansion_status_t reference_step(iems_bess_expansion_state_t *st,
                                                   const iems_bess_expansion_in_t *in,
                                                   iems_bess_expansion_out_t *out) {
    out->active = false;
    out->mode = IEMS_BESS_MODE_IDLE;
    if (st == NULL || in == NULL || !isfinite(in->grid_power_kw) || !isfinite(in->pcs_power_kw) ||
        !isfinite(in->target_kw) || !isfinite(in->end_kw)) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }
    if (!in->enable) {
        memset(st, 0, sizeof(*st));
        return IEMS_BESS_EXPANSION_OK;
    }

    if (in->pcs_power_kw > 0.5 && !st->active) st->active = true;

    iems_bess_mode_t sample;
    if (in->pcs_power_kw < -0.5)
        sample = IEMS_BESS_MODE_CHARGING;
    else if (in->pcs_power_kw > 0.5)
        sample = IEMS_BESS_MODE_DISCHARGING;
    else
        sample = IEMS_BESS_MODE_IDLE;
    if (sample != st->pending_mode) {
        st->pending_mode = sample;
        st->mode_trigger_ms = in->now_ms;
    }
    if (st->mode != st->pending_mode && in->now_ms >= st->mode_trigger_ms &&
        in->now_ms - st->mode_trigger_ms >= 2000u) {
        st->mode = st->pending_mode;
    }

    const bool exit_arm = st->active;
    if (!exit_arm) {
        const bool enter =
            fabs(in->grid_power_kw) >= in->target_kw && st->mode != IEMS_BESS_MODE_CHARGING;
        if (enter) {
            if (!st->trigger) {
                st->trigger = true;
                st->trigger_ms = in->now_ms;
            }
            if (in->now_ms >= st->trigger_ms && in->now_ms - st->trigger_ms >= 2000u) {
                st->active = true;
                st->trigger = false;
            }
        } else {
            st->trigger = false;
        }
    } else {
        const bool exit = in->grid_power_kw < in->end_kw && fabs(in->pcs_power_kw) <= 0.5;
        if (exit) {
            if (!st->trigger) {
                st->trigger = true;
                st->trigger_ms = in->now_ms;
            }
            if (in->now_ms >= st->trigger_ms && in->now_ms - st->trigger_ms >= 30000u) {
                st->active = false;
                st->trigger = false;
            }
        } else {
            st->trigger = false;
        }
    }
    out->active = st->active;
    out->mode = st->mode;
    return IEMS_BESS_EXPANSION_OK;
}

static void print_state(const char *tag, const iems_bess_expansion_state_t *st) {
    printf("%s active=%d trigger=%d trigger_ms=%llu mode=%s pending=%s mode_trigger_ms=%llu\n", tag,
           (int)st->active, (int)st->trigger, (unsigned long long)st->trigger_ms,
           mode_name(st->mode), mode_name(st->pending_mode),
           (unsigned long long)st->mode_trigger_ms);
}

static int property_case(unsigned iter) {
    iems_bess_expansion_state_t st = {0};
    uint64_t seed = (uint64_t)iter * 2654435761u + 7u;
    int violations = 0;

    for (size_t step = 0; step < PROP_STEPS; step++) {
        iems_bess_expansion_in_t in;
        random_input(&seed, &in);
        const iems_bess_expansion_state_t prev = st;
        iems_bess_expansion_state_t ref = prev;
        iems_bess_expansion_state_t again = prev;
        iems_bess_expansion_out_t out = {0};
        iems_bess_expansion_out_t ref_out = {0};
        iems_bess_expansion_out_t again_out = {0};

        const iems_bess_expansion_status_t status = iems_bess_expansion_step(&st, &in, &out);
        const iems_bess_expansion_status_t ref_status = reference_step(&ref, &in, &ref_out);
        const iems_bess_expansion_status_t again_status =
            iems_bess_expansion_step(&again, &in, &again_out);

        bool bad = status != ref_status || out.active != ref_out.active ||
                   out.mode != ref_out.mode || !state_equal(&st, &ref);
        if (bad) {
            violations++;
            if (iter < 10 && violations <= 5) {
                printf("property iter=%u step=%zu mismatch\n", iter, step);
                print_state("  prev", &prev);
                print_state("  got ", &st);
                print_state("  ref ", &ref);
            }
        }
        if (again_status != status || again_out.active != out.active ||
            again_out.mode != out.mode || !state_equal(&again, &st)) {
            violations++;
            if (iter < 10 && violations <= 5) printf("property iter=%u not deterministic\n", iter);
        }
        if (ref_status == IEMS_BESS_EXPANSION_BAD_CONFIG) {
            if (!state_equal(&st, &prev) || out.active || out.mode != IEMS_BESS_MODE_IDLE) {
                violations++;
            }
        }
        if (ref_status == IEMS_BESS_EXPANSION_OK && !in.enable) {
            const iems_bess_expansion_state_t zero = {0};
            if (!state_equal(&st, &zero) || out.active || out.mode != IEMS_BESS_MODE_IDLE) {
                violations++;
            }
        }
        if (ref_status == IEMS_BESS_EXPANSION_OK && out.mode != st.mode) violations++;
        if (ref_status == IEMS_BESS_EXPANSION_OK && in.enable &&
            prev.pending_mode == ref.pending_mode && in.now_ms < prev.mode_trigger_ms &&
            st.mode != prev.mode) {
            violations++;
        }
        if (ref_status == IEMS_BESS_EXPANSION_OK && in.enable && prev.trigger &&
            in.now_ms < prev.trigger_ms && prev.active && !st.active) {
            violations++;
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
    printf("A7 property cases=%u steps=%u failing_cases=%u failures=%u\n", PROPERTY_CASES,
           PROP_STEPS, failing_cases, failures);
    assert_int_equal(failing_cases, 0u);
    assert_int_equal(failures, 0u);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_enable_off_and_bad_config),
        cmocka_unit_test(test_a2_discharge_immediate),
        cmocka_unit_test(test_a3_entry_timers_and_charging_block),
        cmocka_unit_test(test_a4_exit_timers_and_end_boundary),
        cmocka_unit_test(test_a5_mode_stability),
        cmocka_unit_test(test_a6_classification_boundaries),
        cmocka_unit_test(test_a7_property_10k),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
