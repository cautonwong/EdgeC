/**
 * @file test_iems_strategy_host.c
 * @brief P5-03b c9: app strategy host (composition root) behavior.
 *
 * Expected values come from the ticket five-column spec and the documented
 * goldens of tests/test_iems_ev_chain.c (A5) and
 * tests/test_iems_coordinator_strategies.c (c8 single-cfg five slots), never
 * from a run of this implementation. Hand calculations:
 *
 * A1 (five-slot golden): SOC debounce 2000 ms, active 20, charge 10; PF
 *   cycle 2 s, start delay 2 s, q_avail 50, one unit p_max 100; EV trigger
 *   delay 2 s, max_load 1000, expansion 800, ratio 1, min 16, max 500.
 *   t=1000: SOC still PENDING_ON, so economic P=-100; EV trigger latches,
 *     target 0 with has_ev true; PF core's first beat enters STANDBY, Q=0.
 *   t=3000: SOC pending elapsed 2000 >= 2000 -> ACTIVE, P=-charge=-10; EV
 *     elapsed 2000 -> (1000-800)*1 = 200 with has_ev true; PF deviation
 *     starts its 2 s wait, Q=0.
 *   t=5000: PF wait elapsed 2000 -> RUNNING, first command: ff = 300 -
 *     clip(300, +-200.7) = 99.6, q_fb = 1.0 * (300-200.4) * 0.3 = 29.88,
 *     m = (99.6+29.88)/2 = 64.74, clip to q_avail 50, ramp 50*0.03 = 1.5.
 *     SOC keeps -10 and the EV limit stays 200/true.
 * A3 (pacing): PF cycle_s=2, SOC/EV off, 100 ms beats t=1000..7000. The core
 *   advances at t=1000+2000k only: 1000 STANDBY Q=0, 3000 WAITING_START Q=0,
 *   5000 first RUNNING command Q=1.5, 7000 gate hold (now_s 8 - hold_since 6
 *   < hold 3) republishes Q=1.5. Every other beat reports pf:hold with the
 *   held Q, so Q is 0 before 5000 and 1.5 from 5000 on.
 * A4 (cfg copy): clear the caller's cfg/periods/ev_phase after create; the
 *   t=3000 output stays the A1 values (-10 / 200).
 * A5 (result visibility): the c4 economic adapter returns OK with P=0 for an
 *   empty period table and OK with the period target otherwise, so the host
 *   exposes group_result=OK in both reachable cases. The ticket's empty-period
 *   IDLE branch is not reachable through the real economic adapter; see
 *   verify.md.
 * A6 (owner order): a second create on the live host's own storage is
 *   rejected before the memset, so the coordinator and group keep working.
 * A7 (PF create guards): non-finite pf deadband/p_min are rejected like
 *   pf_target.
 * A8 (PF unit bound): unit_count above IEMS_PF_ALLOC_MAX_UNITS is rejected
 *   with zero coordinator calls.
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

#include "iems_ev_phase.h"
#include "iems_microgrid_coordinator.h"
#include "iems_pf_alloc.h"
#include "iems_strategy_host.h"

#define EPS 1e-9
#define EV_MIN 16.0
#define EV_MAX 500.0
#define EV_CHARGE_KW 10.0
#define SOC_ACTIVE_PCT 20.0
#define SOC_INACTIVE_PCT 25.0
#define SOC_DEBOUNCE_MS 2000u
#define ACTIVE_LIMIT 200.0

/* One cfg carries the SOC, PF and EV families (ev_chain A5 / c8 five-slot). */
static iems_strategy_config_t chain_cfg(void) {
    iems_strategy_config_t cfg;
    { volatile unsigned char *p=(volatile unsigned char*)&cfg; for(size_t i=0;i<sizeof cfg;i++) p[i]=0; }
    cfg.u.soc_keep.enable = true;
    cfg.u.soc_keep.active_soc = SOC_ACTIVE_PCT;
    cfg.u.soc_keep.inactive_soc = SOC_INACTIVE_PCT;
    cfg.u.soc_keep.charge_kw = EV_CHARGE_KW;
    cfg.u.soc_keep.debounce_ms = SOC_DEBOUNCE_MS;
    cfg.u.pf.pf_target = 0.97;
    cfg.u.pf.deadband = 0.02;
    cfg.u.pf.p_min_kw = 2.5;
    cfg.u.pf.cycle_s = 2;
    cfg.u.pf.start_delay_s = 2;
    cfg.u.pf.hold_s = 3;
    cfg.u.pf.reactive_mode = 1;
    cfg.u.ev.enable = true;
    cfg.u.ev.max_load_kw = 1000.0;
    cfg.u.ev.overload_start_kw = 800.0;
    return cfg;
}

/* From test_iems_ev_strategy.c: min 16, max 500, ratio 1, 2 s trigger. */
static iems_ev_phase_cfg_t chain_ev_phase(void) {
    iems_ev_phase_cfg_t phase;
    memset(&phase, 0, sizeof phase);
    phase.trigger_cfg.min_limit_kw = EV_MIN;
    phase.trigger_cfg.max_limit_kw = EV_MAX;
    phase.trigger_cfg.ratio = 1.0;
    phase.trigger_cfg.trigger_delay_ms = IEMS_EV_TRIGGER_DEFAULT_DELAY_MS;
    phase.active_cfg.min_limit_kw = EV_MIN;
    phase.active_cfg.max_limit_kw = EV_MAX;
    phase.active_cfg.add_threshold_kw = 5.0;
    phase.active_cfg.reduce_threshold_kw = 10.0;
    phase.active_cfg.ratio = 1.0;
    phase.active_cfg.expansion_start_kw = 800.0;
    phase.active_cfg.up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS;
    phase.active_cfg.down_delay_ms = IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS;
    phase.active_cfg.stable_delay_ms = IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS;
    phase.active_cfg.exit_delay_ms = IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS;
    phase.overload_enter_delay_ms = IEMS_EV_OVERLOAD_ENTER_MS;
    phase.overload_recover_delay_ms = IEMS_EV_OVERLOAD_RECOVER_MS;
    return phase;
}

static void pf_unit_init(iems_pf_alloc_unit_t *unit) {
    memset(unit, 0, sizeof *unit);
    *unit = (iems_pf_alloc_unit_t){
        .weight = 1.0, .p_max_kw = 100.0, .p_cur_kw = 0.0, .eligible = true, .failed = false};
}

/* c8 period helper: the coordinator applies the period SOC bounds, so an
 * all-day plan needs the full 0..100 range or the period narrows the ceiling
 * to 0 and the economic target is zeroed as SOC_LIMIT. */
static iems_td_period_t all_day_period(double target_power_kw) {
    return (iems_td_period_t){.start_sec = 0,
                              .end_sec = 86400,
                              .target_power_kw = target_power_kw,
                              .soc_min_pct = 0.0,
                              .soc_max_pct = 100.0};
}

/* A1/A4/A5 tick vector: grid 800, q 300, pf 0.9, EV 1.5 kW, SOC 19%. */
static iems_strategy_host_tick_t tick_at(uint64_t now_ms, iems_pf_alloc_unit_t *unit,
                                         iems_pf_alloc_out_t *pf_out) {
    iems_strategy_host_tick_t tick;
    memset(&tick, 0, sizeof tick);
    tick.now_ms = now_ms;
    tick.minute_of_day = 12u * 60u;
    tick.p_grid_kw = 800.0;
    tick.p_ev_kw = 1.5;
    tick.soc_pct = 19.0;
    tick.grid_q_kvar = 300.0;
    tick.grid_pf = 0.9;
    tick.grid_s_kva = 800.0;
    tick.grid_online = true;
    tick.all_online = true;
    tick.any_pcs_online = true;
    tick.q_avail_kvar = 50.0;
    tick.pf_units = unit;
    tick.pf_out_units = pf_out;
    tick.pf_unit_count = 1;
    tick.ev_max_grid_kw = 850.0;
    return tick;
}

static void assert_close(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

static void print_out(const char *tag, const iems_strategy_host_output_t *out) {
    printf(
        "%s t=%llu P=%.6f Q=%.6f PV=%.6f EV=%.6f has_ev=%d group=%d "
        "anti=%d demand=%d avg=%.6f\n",
        tag, (unsigned long long)out->ts_ms, out->pcs_p_kw, out->pcs_q_kvar, out->pv_limit_kw,
        out->ev_limit_kw, (int)out->has_ev_limit, (int)out->group_result,
        (int)out->anti_reverse_active, (int)out->demand_shaving_active, out->demand_15min_avg_kw);
}

/* The singleton owner guard is process state: a failed assertion must not
 * leave a live host behind for the next test. Per-test teardown destroys it. */
static iems_strategy_host_t *g_live_host;

static iems_strategy_host_t *create_live(iems_strategy_host_storage_t *storage,
                                         const iems_strategy_host_config_t *hc,
                                         const char **out_error) {
    iems_strategy_host_t *host = iems_strategy_host_create_in(storage, hc, out_error);
    if (host) g_live_host = host;
    return host;
}

static void destroy_live(void) {
    if (g_live_host) iems_strategy_host_destroy(g_live_host);
    g_live_host = NULL;
}

static int test_setup(void **state) {
    (void)state;
    return 0;
}

static int test_teardown(void **state) {
    (void)state;
    destroy_live();
    return 0;
}

/* ------------------------------------------------------------------- A1 */

static void test_a1_five_slot_golden(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;
    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    printf("A1 create err=%s\n", err ? err : "(null)");
    assert_non_null(host);
    assert_null(err);

    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;

    iems_strategy_host_tick_t tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A1 t=1000", &out);
    assert_close(out.pcs_p_kw, -100.0, "A1 t=1000 economic P");
    assert_close(out.pcs_q_kvar, 0.0, "A1 t=1000 PF standby Q");
    assert_true(out.has_ev_limit);
    assert_close(out.ev_limit_kw, 0.0, "A1 t=1000 EV waiting target");

    tick = tick_at(3000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A1 t=3000", &out);
    assert_close(out.pcs_p_kw, -10.0, "A1 t=3000 SOC charge P");
    assert_close(out.pcs_q_kvar, 0.0, "A1 t=3000 PF waiting Q");
    assert_true(out.has_ev_limit);
    assert_close(out.ev_limit_kw, ACTIVE_LIMIT, "A1 t=3000 EV (1000-800)*1");
    assert_int_equal(out.group_result, IEMS_STRAT_OK);

    tick = tick_at(5000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A1 t=5000", &out);
    assert_close(out.pcs_p_kw, -10.0, "A1 t=5000 SOC keeps P");
    assert_close(out.pcs_q_kvar, 1.5, "A1 t=5000 PF first ramp 50*0.03");
    assert_close(out.pv_limit_kw, 0.0, "A1 PV fallback is p_pv");
    assert_true(out.has_ev_limit);
    assert_close(out.ev_limit_kw, ACTIVE_LIMIT, "A1 t=5000 EV stays independent");
    assert_int_equal(out.group_result, IEMS_STRAT_OK);
    assert_int_equal(out.ts_ms, 5000u);
    assert_false(out.anti_reverse_active);
    assert_false(out.demand_shaving_active);
    assert_close(out.demand_15min_avg_kw, 1.5, "A1 window average of net load 1.5");

    destroy_live();
}

/* ------------------------------------------------------------------- A2 */

static void expect_create_failure(iems_strategy_host_storage_t *storage,
                                  const iems_strategy_host_config_t *hc, const char *code) {
    uint8_t zero[sizeof *storage];
    memset(zero, 0, sizeof zero);
    const char *err = "not cleared";
    iems_strategy_host_t *host = iems_strategy_host_create_in(storage, hc, &err);
    /* A tree missing this guard creates a live host; release the process
     * singleton before the assertion aborts the test. */
    if (host) iems_strategy_host_destroy(host);
    printf("A2 create reject code=%s err=%s\n", code, err ? err : "(null)");
    assert_null(host);
    assert_non_null(err);
    assert_string_equal(err, code);
    assert_memory_equal(storage, zero, sizeof *storage);
}

static void test_a2_guards(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;

    /* Invalid configs fail before any coordinator call (no live host yet). */
    expect_create_failure(&storage, NULL, "config");
    iems_strategy_host_config_t bad = hc;
    bad.ev_phase.active_cfg.max_limit_kw = 10.0; /* max < min 16 */
    expect_create_failure(&storage, &bad, "ev_phase");
    bad = hc;
    bad.ev_phase.active_cfg.ratio = NAN;
    expect_create_failure(&storage, &bad, "ev_phase");
    bad = hc;
    bad.period_count = IEMS_MAX_SCHEDULE_SLOTS + 1;
    expect_create_failure(&storage, &bad, "period_count");
    bad = hc;
    bad.beat_ms = 99;
    expect_create_failure(&storage, &bad, "beat_ms");
    bad = hc;
    bad.cfg.u.soc_keep.active_soc = 30.0; /* active > inactive 25 */
    expect_create_failure(&storage, &bad, "soc_keep");
    bad = hc;
    bad.cfg.u.pf.pf_target = NAN;
    expect_create_failure(&storage, &bad, "pf_target");
    bad = hc;
    bad.period_count = 1;
    bad.periods = NULL;
    expect_create_failure(&storage, &bad, "periods");
    bad = hc;
    bad.coord = NULL;
    expect_create_failure(&storage, &bad, "coord");
    bad = hc;
    bad.ev_cp_max_kw = 0.0;
    expect_create_failure(&storage, &bad, "ev_cp_max");
    bad = hc;
    bad.ev_grid_threshold_kw = NAN;
    expect_create_failure(&storage, &bad, "ev_threshold");
    bad = hc;
    bad.cfg.u.soc_keep.charge_kw = NAN;
    expect_create_failure(&storage, &bad, "soc_keep");

    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    assert_non_null(host);
    assert_null(err);

    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;

    iems_strategy_host_tick_t tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);

    iems_microgrid_coordinator_t before = coord;
    iems_strategy_host_output_t sentinel;
    memset(&sentinel, 0xA5, sizeof sentinel);

    tick = tick_at(0, &unit, &pf_out);
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), -1);
    assert_memory_equal(&out, &sentinel, sizeof out);
    assert_memory_equal(&coord, &before, sizeof coord);

    tick = tick_at(1000, &unit, &pf_out); /* not strictly increasing */
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), -1);
    assert_memory_equal(&out, &sentinel, sizeof out);
    assert_memory_equal(&coord, &before, sizeof coord);

    tick = tick_at(999, &unit, &pf_out);
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), -1);
    assert_memory_equal(&out, &sentinel, sizeof out);
    assert_memory_equal(&coord, &before, sizeof coord);

    tick = tick_at(2000, &unit, &pf_out);
    tick.pf_units = NULL;
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), -1);
    assert_memory_equal(&out, &sentinel, sizeof out);
    assert_memory_equal(&coord, &before, sizeof coord);

    tick = tick_at(2000, &unit, &pf_out);
    tick.pf_out_units = NULL;
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), -1);
    assert_memory_equal(&out, &sentinel, sizeof out);
    assert_memory_equal(&coord, &before, sizeof coord);

    /* A second live host would retarget the first host's static descriptors. */
    iems_strategy_host_storage_t storage2;
    const char *err2 = NULL;
    assert_null(iems_strategy_host_create_in(&storage2, &hc, &err2));
    assert_string_equal(err2, "owner");

    /* The rejected second host leaves the first one usable. */
    tick = tick_at(3000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A2 first host after second reject", &out);
    assert_close(out.pcs_p_kw, -10.0, "A2 first host still drives its own ctx");

    destroy_live();

    /* destroy releases the singleton guard; the same storage can be reused. */
    err = NULL;
    host = create_live(&storage, &hc, &err);
    assert_non_null(host);
    assert_null(err);
    tick = tick_at(4000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    destroy_live();
}

/* ------------------------------------------------------------------- A3 */

static void test_a3_pf_pacing(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    cfg.u.soc_keep.enable = false;
    cfg.u.ev.enable = false;
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;
    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    assert_non_null(host);

    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;

    for (uint64_t now_ms = 1000; now_ms <= 7000; now_ms += 100) {
        iems_strategy_host_tick_t tick = tick_at(now_ms, &unit, &pf_out);
        tick.p_ev_kw = 0.0;
        tick.soc_pct = 50.0;
        assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
        print_out("A3", &out);
        assert_close(out.pcs_p_kw, -100.0, "A3 economic P");
        assert_false(out.has_ev_limit);
        assert_close(out.ev_limit_kw, 0.0, "A3 EV off");
        assert_int_equal(out.group_result, IEMS_STRAT_OK);
        const double expected_q = now_ms < 5000 ? 0.0 : 1.5;
        assert_close(out.pcs_q_kvar, expected_q, "A3 paced Q");
    }

    destroy_live();
}

/* ------------------------------------------------------------------- A4 */

static void test_a4_cfg_copy(void **state) {
    (void)state;
    iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;
    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    assert_non_null(host);

    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;

    iems_strategy_host_tick_t tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);

    { volatile unsigned char *p=(volatile unsigned char*)&cfg; for(size_t i=0;i<sizeof cfg;i++) p[i]=0; }
    { volatile unsigned char *p=(volatile unsigned char*)periods; for(size_t i=0;i<sizeof periods;i++) p[i]=0; }
    memset(&ev_phase, 0, sizeof ev_phase);

    tick = tick_at(3000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A4 after caller clear", &out);
    assert_close(out.pcs_p_kw, -10.0, "A4 SOC cfg copy");
    assert_true(out.has_ev_limit);
    assert_close(out.ev_limit_kw, ACTIVE_LIMIT, "A4 EV cfg copy");

    destroy_live();
}

/* ------------------------------------------------------------------- A5 */

static void test_a5_result_visible(void **state) {
    (void)state;
    iems_strategy_config_t cfg;
    { volatile unsigned char *p=(volatile unsigned char*)&cfg; for(size_t i=0;i<sizeof cfg;i++) p[i]=0; }
    iems_strategy_host_config_t hc = {
        .coord = NULL,
        .cfg = cfg,
        .periods = NULL,
        .period_count = 0,
        .pf_enabled = false,
        .ev_grid_threshold_kw = 0.0,
        .ev_cp_max_kw = 0.0,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;
    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;

    /* Empty period table: the c4 economic adapter still returns OK with P=0,
     * so the coordinator records OK and the host reports group_result=OK. */
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    hc.coord = &coord;
    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    assert_non_null(host);
    iems_strategy_host_tick_t tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A5 empty periods", &out);
    assert_int_equal(out.group_result, IEMS_STRAT_OK);
    assert_int_equal(out.group_result, coord.last_group_result);
    assert_close(out.pcs_p_kw, 0.0, "A5 economic no-period target");

    destroy_live();

    /* Normal plan: the period target is the group's P result. */
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord2;
    iems_coordinator_init(&coord2, 630.0, 500.0);
    hc.coord = &coord2;
    hc.periods = periods;
    hc.period_count = 1;
    err = NULL;
    host = create_live(&storage, &hc, &err);
    assert_non_null(host);
    tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A5 normal plan", &out);
    assert_int_equal(out.group_result, IEMS_STRAT_OK);
    assert_close(out.pcs_p_kw, -100.0, "A5 economic plan P");

    destroy_live();
}

/* ------------------------------------------------------------------- A6 */

/* A second create on the live host's own storage must be rejected before the
 * storage is touched: the owner guard runs before the memset, so the live
 * host keeps its coordinator and group. */
static void test_a6_same_storage_owner_reject(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;
    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    assert_non_null(host);

    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;
    iems_strategy_host_tick_t tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);

    /* Same storage: rejected without zeroing the live host. */
    const char *again = NULL;
    assert_null(iems_strategy_host_create_in(&storage, &hc, &again));
    assert_string_equal(again, "owner");

    tick = tick_at(3000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);
    print_out("A6 same-storage reject", &out);
    assert_close(out.pcs_p_kw, -10.0, "A6 coordinator slot survives");
    assert_close(out.pcs_q_kvar, 0.0, "A6 PF slot survives");
    assert_int_equal(out.group_result, IEMS_STRAT_OK);

    destroy_live();
}

/* ------------------------------------------------------------------- A7 */

/* PF finite-config guards at create: deadband and p_min are validated like
 * pf_target when pf_enabled. */
static void test_a7_pf_create_guards(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;

    iems_strategy_host_config_t bad = hc;
    bad.cfg.u.pf.deadband = NAN;
    expect_create_failure(&storage, &bad, "pf_deadband");
    bad = hc;
    bad.cfg.u.pf.p_min_kw = INFINITY;
    expect_create_failure(&storage, &bad, "pf_p_min");
}

/* ------------------------------------------------------------------- A8 */

/* A PF unit_count above the allocator bound is rejected at the host boundary,
 * before any coordinator call. */
static void test_a8_pf_unit_count_bound(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {all_day_period(-100.0)};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_strategy_config_t cfg = chain_cfg();
    iems_ev_phase_cfg_t ev_phase = chain_ev_phase();
    iems_strategy_host_config_t hc = {
        .coord = &coord,
        .cfg = cfg,
        .periods = periods,
        .period_count = 1,
        .ev_phase = ev_phase,
        .pf_enabled = true,
        .ev_grid_threshold_kw = 1000.0,
        .ev_cp_max_kw = EV_MAX,
        .beat_ms = 100,
    };
    iems_strategy_host_storage_t storage;
    const char *err = NULL;
    iems_strategy_host_t *host = create_live(&storage, &hc, &err);
    assert_non_null(host);

    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    pf_unit_init(&unit);
    memset(&pf_out, 0, sizeof pf_out);
    iems_strategy_host_output_t out;
    iems_strategy_host_tick_t tick = tick_at(1000, &unit, &pf_out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), 0);

    iems_microgrid_coordinator_t before = coord;
    iems_strategy_host_output_t sentinel;
    memset(&sentinel, 0xA5, sizeof sentinel);
    tick = tick_at(2000, &unit, &pf_out);
    tick.pf_unit_count = IEMS_PF_ALLOC_MAX_UNITS + 1u;
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(iems_strategy_host_step(host, &tick, &out), -1);
    assert_memory_equal(&out, &sentinel, sizeof out);
    assert_memory_equal(&coord, &before, sizeof coord);

    destroy_live();
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_a1_five_slot_golden, test_setup, test_teardown),
        cmocka_unit_test_setup_teardown(test_a2_guards, test_setup, test_teardown),
        cmocka_unit_test_setup_teardown(test_a3_pf_pacing, test_setup, test_teardown),
        cmocka_unit_test_setup_teardown(test_a4_cfg_copy, test_setup, test_teardown),
        cmocka_unit_test_setup_teardown(test_a5_result_visible, test_setup, test_teardown),
        cmocka_unit_test_setup_teardown(test_a6_same_storage_owner_reject, test_setup,
                                        test_teardown),
        cmocka_unit_test_setup_teardown(test_a7_pf_create_guards, test_setup, test_teardown),
        cmocka_unit_test_setup_teardown(test_a8_pf_unit_count_bound, test_setup, test_teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
