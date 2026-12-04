/**
 * @file test_iems_ev_chain.c
 * @brief P5-03c EV-chain seam: coordinator port -> group EV slot -> hub plan.
 *
 * The chain under test is the production wiring, not a fake:
 * iems_coordinator_evaluate_cycle_periods_port fills the snapshot and calls
 * the caller's group once; the group's EV slot runs the real
 * iems_ev_strategy adapter (the phase owner, one evaluate per tick); the
 * coordinator publishes that adapter's EV_LIMIT as target_ev_limit_kw /
 * has_ev_limit; the test hands the same limit plus raw pile samples to
 * iems_ev_hub_step, which assembles and plans every pile. The hub receives no
 * phase state and no second adapter call.
 *
 * Expected values come from the ticket five-column spec and the documented
 * goldens of test_iems_ev_strategy.c, test_iems_coordinator_strategies.c
 * (c8 five-slot cfg) and test_iems_ev_hub_step.c, never from a run of this
 * implementation. Hand calculations:
 *
 * A1 (ACTIVE chain): cfg u.ev max_load=1000, overload_start=800, ratio 1,
 *   cp 1.5, grid 800.
 *   t=1000: cp >= 1 -> latch trigger, elapsed 0 < 2000 -> WAITING, target 0.
 *   t=3000: elapsed 2000 >= 2000 -> TRIGGERED, target
 *     floor((1000 - 800) * 1) = 200, phase INACTIVE -> ACTIVE,
 *     active.prev_target = 200. The group merges EV_LIMIT 200, so
 *     has_ev_limit=true and target_ev_limit_kw=200.
 *   Hub with the hub-step A1 pile vector (2 online need 10 / rated 5 / min 2 /
 *   real 5 with times 20 and 10, 1 offline offline_power 3, 1 non-enumerated),
 *   FCFS, limit 200, control on: FCFS first pass min(10,5)=5 each, base need
 *   fill raises both to 10, offline_total 3; assigned [10,10,0,0], values
 *   [10,10,3,0], remaining 200 - 3 - 20 = 177, idle 0.
 * A2 (IDLE chain): cp 0 -> trigger IDLE, target min_limit 16, so
 *   has_ev_limit=true and target_ev_limit_kw=16. Hub with the hub-step A3
 *   negative-need pile (type 6, rated 60, min 1, SET_POWER absent, raw 0x7801
 *   -> need -8), FCFS, limit 16, control on: need <= 0 skips FCFS; base min
 *   fill has available 16 >= min 1 -> assigned 1; value 1, remaining 15.
 * A3 (control off): the ACTIVE tick's limit 200 and a 16 limit give the same
 *   write surface (NO_STRATEGY): online rated 5, offline 3, invalid
 *   unwritten; remaining 200 - 3 - 10 = 187 and 16 - 3 - 10 = 3.
 * A5 (channels independent): one t=3000 tick carries SOC charge
 *   (19 <= active 20, 2000 ms elapsed since the t=1000 pending edge -> ACTIVE,
 *   P = -charge 10), PF RUNNING (p 800, q 300, pf 0.9, q_avail 50: q_target
 *   clip(300, +-199.97) = 199.97, feed-forward 100.03 plus feedback 30, so
 *   the raw command exceeds q_avail and the 0.03 ramp caps the first step at
 *   50 * 0.03 = +1.5) and the same EV ACTIVE 200. P and Q are the group's own
 *   channel outputs; the EV limit stays independently visible and drives the
 *   hub.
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

#include "iems_coordinator_strategies.h"
#include "iems_ev_hub_step.h"
#include "iems_ev_strategy.h"
#include "iems_microgrid_coordinator.h"
#include "iems_pf_strategy.h"
#include "iems_soc_strategy.h"

static iems_strategy_t g_soc_strategy_storage;

#define EPS 1e-9
#define EV_MIN 16.0
#define EV_MAX 500.0
#define EV_CHARGE_KW 10.0
#define SOC_ACTIVE_PCT 20.0
#define SOC_INACTIVE_PCT 25.0
#define SOC_DEBOUNCE_MS 2000u
#define ACTIVE_LIMIT 200.0

/* One cfg carries the SOC, PF and EV families (c8 five-slot pattern). */
static iems_strategy_config_t chain_cfg(void) {
    iems_strategy_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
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

typedef struct {
    iems_soc_strategy_ctx_t soc;
    iems_pf_strategy_ctx_t pf;
    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t pf_out;
    iems_ev_strategy_ctx_t ev;
    iems_strategy_group_t group;
} fixture_t;

/* From test_iems_ev_strategy.c: min 16, max 500, ratio 1, 2 s trigger. */
static void ev_init(iems_ev_strategy_ctx_t *ctx) {
    memset(ctx, 0, sizeof *ctx);
    ctx->phase_cfg.trigger_cfg.min_limit_kw = EV_MIN;
    ctx->phase_cfg.trigger_cfg.max_limit_kw = EV_MAX;
    ctx->phase_cfg.trigger_cfg.ratio = 1.0;
    ctx->phase_cfg.trigger_cfg.trigger_delay_ms = IEMS_EV_TRIGGER_DEFAULT_DELAY_MS;
    ctx->phase_cfg.active_cfg.min_limit_kw = EV_MIN;
    ctx->phase_cfg.active_cfg.max_limit_kw = EV_MAX;
    ctx->phase_cfg.active_cfg.add_threshold_kw = 5.0;
    ctx->phase_cfg.active_cfg.reduce_threshold_kw = 10.0;
    ctx->phase_cfg.active_cfg.ratio = 1.0;
    ctx->phase_cfg.active_cfg.expansion_start_kw = 800.0;
    ctx->phase_cfg.active_cfg.up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS;
    ctx->phase_cfg.active_cfg.down_delay_ms = IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS;
    ctx->phase_cfg.active_cfg.stable_delay_ms = IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS;
    ctx->phase_cfg.active_cfg.exit_delay_ms = IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS;
    ctx->phase_cfg.overload_enter_delay_ms = 3000;
    ctx->phase_cfg.overload_recover_delay_ms = 5000;
    ctx->grid_threshold_kw = 1000.0;
    ctx->cp_max_kw = EV_MAX;
    ctx->max_grid_kw = 850.0;
    ctx->enabled = true;
}

/* From test_iems_coordinator_strategies.c: one unit, 50 kvar available. */
static void pf_init(fixture_t *f) {
    memset(&f->pf, 0, sizeof f->pf);
    memset(&f->unit, 0, sizeof f->unit);
    memset(&f->pf_out, 0, sizeof f->pf_out);
    f->pf.enabled = true;
    f->pf.q_avail_kvar = 50.0;
    f->pf.units = &f->unit;
    f->pf.unit_count = 1;
    f->pf.out_units = &f->pf_out;
    f->unit = (iems_pf_alloc_unit_t){
        .weight = 1.0, .p_max_kw = 100.0, .p_cur_kw = 0.0, .eligible = true, .failed = false};
}

/* RUNNING prewarm with no gain identification and an open gate. */
static void pf_running(fixture_t *f) {
    pf_init(f);
    f->pf.core.decision.state = IEMS_PF_STATE_RUNNING;
    f->pf.core.cycle.gain = iems_pf_gain_state_init();
    f->pf.core.cycle.q_last_cmd = 0.0;
    f->pf.core.cycle.q_cmd_model = 0.0;
    f->pf.core.cycle.q_cmd_model_prev = 0.0;
    f->pf.core.cycle.q_pcc_prev_eval = 0.0;
    f->pf.core.cycle.gain_id_ready = false;
    f->pf.core.cycle.skip_overshoot = true;
    f->pf.core.cycle.gate.hold_since_s = 0;
}

static void fixture_init(fixture_t *f, iems_microgrid_coordinator_t *coord) {
    memset(f, 0, sizeof *f);
    ev_init(&f->ev);
    f->group.economic = iems_coordinator_economic_strategy(coord);
    f->group.anti_rev = iems_coordinator_anti_rev_strategy(coord);
    f->group.ev = iems_ev_strategy(&f->ev);
}

static void port_init(iems_coordinator_cycle_port_t *port, const iems_strategy_config_t *cfg,
                      const iems_strategy_group_t *group) {
    memset(port, 0, sizeof *port);
    port->grid_online = true;
    port->all_online = true;
    port->cfg = cfg;
    port->group = group;
}

static void tick(iems_microgrid_coordinator_t *coord, iems_coordinator_cycle_port_t *port,
                 uint64_t now_ms, double grid_kw, double cp_kw, double soc_pct,
                 const iems_td_period_t *periods, size_t count) {
    port->now_ms = now_ms;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         coord, grid_kw, 0.0, 0.0, cp_kw, soc_pct, 12, 0, periods, count, port),
                     0);
}

/* --------------------------------------------------------------- hub side */

#define HUB_PILES 4

typedef struct {
    iems_ev_run_pile_t piles_out[HUB_PILES];
    double assigned[HUB_PILES];
    bool write[HUB_PILES];
    double value[HUB_PILES];
    double remaining;
    uint32_t idle;
    bool no_weight;
} hub_out_t;

static iems_ev_hub_pile_in_t a1_pile(double set_kw, int32_t sec_a) {
    iems_ev_hub_pile_in_t in = {0};
    in.enumerated = true;
    in.read_ok = true;
    in.online = true;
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

/* test_iems_ev_hub_step.c A1 vector: two online, one offline, one absent. */
static void a1_piles(iems_ev_hub_pile_in_t piles[HUB_PILES]) {
    piles[0] = a1_pile(10.0, 20);
    piles[1] = a1_pile(10.0, 10);
    piles[2] = a1_pile(0.0, 0);
    piles[2].read_ok = false;
    piles[2].offline_power_present = true;
    piles[2].offline_power_kw = 3.0;
    memset(&piles[3], 0, sizeof piles[3]);
}

/* test_iems_ev_hub_step.c A3 vector: SET_POWER absent, raw 0x7801 -> need -8. */
static iems_ev_hub_pile_in_t negative_need_pile(void) {
    iems_ev_hub_pile_in_t in = {0};
    in.enumerated = true;
    in.read_ok = true;
    in.online = true;
    in.charger_type = 6;
    in.rated_present = true;
    in.rated_power_kw = 60.0;
    in.min_present = true;
    in.min_set_power_kw = 1.0;
    in.power_adjust_raw = 0x7801;
    in.real_power_kw = 10.0;
    in.charge_sec_a = 10;
    in.charge_sec_b = 10;
    return in;
}

static void hub_run(const char *tag, const iems_ev_hub_pile_in_t *piles, size_t count,
                    double limit_kw, bool control, hub_out_t *out) {
    memset(out, 0, sizeof *out);
    iems_ev_hub_io_t io = {0};
    io.limit_kw = limit_kw;
    io.strategy = IEMS_EV_PLAN_FCFS;
    io.control_enabled = control;
    io.piles = piles;
    io.count = count;
    io.piles_out = out->piles_out;
    io.assigned_kw = out->assigned;
    io.write = out->write;
    io.value_kw = out->value;
    io.remaining_kw = &out->remaining;
    io.idle_count = &out->idle;
    io.no_weight = &out->no_weight;
    const iems_ev_hub_status_t status = iems_ev_hub_step(&io);
    printf("%s status=%d limit=%.6g control=%d\n", tag, (int)status, limit_kw, (int)control);
    for (size_t i = 0; i < count; i++) {
        printf("  pile[%zu] assigned=%.6g write=%d value=%.6g\n", i, out->assigned[i],
               (int)out->write[i], out->value[i]);
    }
    printf("  remaining=%.6g idle=%u no_weight=%d\n", out->remaining, out->idle,
           (int)out->no_weight);
    assert_int_equal(status, IEMS_EV_HUB_OK);
}

static void assert_close(double actual, double expected, const char *what) {
    if (fabs(actual - expected) > EPS) {
        printf("MISMATCH %s actual=%.12f expected=%.12f\n", what, actual, expected);
    }
    assert_true(fabs(actual - expected) <= EPS);
}

/* Padding bytes in the phase state come from stack locals and differ between
 * two evaluations of the same inputs, so compare the documented fields. */
static void assert_phase_equal(const iems_ev_phase_state_t *actual,
                               const iems_ev_phase_state_t *expected, const char *what) {
    assert_int_equal(actual->phase, expected->phase);
    assert_int_equal(actual->trigger.active, expected->trigger.active);
    assert_int_equal(actual->trigger.trigger, expected->trigger.trigger);
    assert_int_equal(actual->trigger.trigger_since_ms, expected->trigger.trigger_since_ms);
    assert_int_equal(actual->overload.latched, expected->overload.latched);
    assert_int_equal(actual->overload.since_ms, expected->overload.since_ms);
    assert_int_equal(actual->overload.active, expected->overload.active);
    assert_int_equal(actual->overload.last_over_ms, expected->overload.last_over_ms);
    assert_close(actual->active.prev_target_kw, expected->active.prev_target_kw, what);
    assert_int_equal(actual->active.up_trigger, expected->active.up_trigger);
    assert_int_equal(actual->active.up_since_ms, expected->active.up_since_ms);
    assert_int_equal(actual->active.down_trigger, expected->active.down_trigger);
    assert_int_equal(actual->active.down_since_ms, expected->active.down_since_ms);
    assert_int_equal(actual->active.stable, expected->active.stable);
    assert_int_equal(actual->active.stable_since_ms, expected->active.stable_since_ms);
    assert_int_equal(actual->active.exit_trigger, expected->active.exit_trigger);
    assert_int_equal(actual->active.exit_since_ms, expected->active.exit_since_ms);
}

static void assert_a1_plan(const hub_out_t *out) {
    assert_close(out->assigned[0], 10.0, "A1 assigned0");
    assert_close(out->assigned[1], 10.0, "A1 assigned1");
    assert_close(out->assigned[2], 0.0, "A1 offline assigned");
    assert_close(out->assigned[3], 0.0, "A1 invalid assigned");
    assert_true(out->write[0] && out->write[1] && out->write[2]);
    assert_false(out->write[3]);
    assert_close(out->value[0], 10.0, "A1 value0");
    assert_close(out->value[1], 10.0, "A1 value1");
    assert_close(out->value[2], 3.0, "A1 offline value");
    assert_close(out->value[3], 0.0, "A1 invalid value");
    assert_close(out->remaining, 177.0, "A1 remaining 200 - 3 - 20");
    assert_int_equal(out->idle, 0u);
    assert_false(out->no_weight);
    assert_close(out->piles_out[0].need_kw, 10.0, "A1 assembled need");
    assert_true(out->piles_out[2].valid && out->piles_out[2].offline);
    assert_false(out->piles_out[3].valid);
}

/* ------------------------------------------------------------------- A1 */

static void test_a1_active_chain(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {
        {.start_sec = 0, .end_sec = 86400, .target_power_kw = -100.0}};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, &coord);
    iems_strategy_config_t cfg = chain_cfg();
    iems_coordinator_cycle_port_t port;
    port_init(&port, &cfg, &f.group);
    port.grid_s_kva = 800.0;

    tick(&coord, &port, 1000, 800.0, 1.5, 19.0, periods, 1);
    printf("A1 t=1000 phase=%d target=%.6f has_ev=%d trigger=%d since=%llu\n",
           (int)f.ev.phase.phase, coord.target_ev_limit_kw, (int)coord.has_ev_limit,
           (int)f.ev.phase.trigger.trigger,
           (unsigned long long)f.ev.phase.trigger.trigger_since_ms);
    assert_int_equal(f.ev.phase.phase, IEMS_EV_PHASE_INACTIVE);
    assert_true(f.ev.phase.trigger.trigger);
    assert_int_equal(f.ev.phase.trigger.trigger_since_ms, 1000u);
    assert_true(coord.has_ev_limit);
    assert_close(coord.target_ev_limit_kw, 0.0, "A1 waiting target");

    const iems_ev_phase_state_t pre_tick = f.ev.phase;

    tick(&coord, &port, 3000, 800.0, 1.5, 19.0, periods, 1);
    printf("A1 t=3000 phase=%d target=%.6f has_ev=%d prev_target=%.6f\n", (int)f.ev.phase.phase,
           coord.target_ev_limit_kw, (int)coord.has_ev_limit, f.ev.phase.active.prev_target_kw);
    assert_int_equal(f.ev.phase.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(f.ev.phase.active.prev_target_kw, ACTIVE_LIMIT, "A1 prev_target");
    assert_true(coord.has_ev_limit);
    assert_close(coord.target_ev_limit_kw, ACTIVE_LIMIT, "A1 target (1000-800)*1");

    /* A4: replaying the same adapter from the pre-tick state with the exact
     * snapshot must land on the group's post-tick phase. Two evaluates in the
     * tick would advance ACTIVE's sub-state past this single-step result. */
    const iems_ev_phase_state_t post_tick = f.ev.phase;
    iems_ev_strategy_ctx_t replay = f.ev;
    replay.phase = pre_tick;
    iems_strategy_input_t in = {0};
    in.clock.ts_ms = 3000;
    in.clock.minute_of_day = 12u * 60u;
    in.grid.p_kw = 800.0;
    in.grid.s_kva = 800.0;
    in.grid.pf = 0.0;
    in.grid.online = 1;
    in.system.ev_p_kw = 1.5;
    in.system.all_online = 1;
    in.cfg = &cfg;
    in.auto_mode = true;
    iems_strategy_output_t out;
    const iems_strategy_t *s = iems_ev_strategy(&replay);
    const iems_strategy_result_t rc = s->ops->step(s->self, &in, &out);
    printf("A4 replay rc=%d ev=%.6f phase=%d\n", (int)rc, out.setpoints.ev_limit_kw,
           (int)replay.phase.phase);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_close(out.setpoints.ev_limit_kw, ACTIVE_LIMIT, "A4 replay target");
    assert_phase_equal(&replay.phase, &post_tick, "A4 replay next_state");

    /* The hub consumes the limit only; it must not touch the phase bytes. */
    iems_ev_hub_pile_in_t piles[HUB_PILES];
    a1_piles(piles);
    hub_out_t hub;
    hub_run("A1 hub", piles, HUB_PILES, coord.target_ev_limit_kw, true, &hub);
    assert_a1_plan(&hub);
    assert_memory_equal(&f.ev.phase, &post_tick, sizeof post_tick);
    /* Restore the static EV handle's self before any further group tick. */
    f.group.ev = iems_ev_strategy(&f.ev);
}

/* ------------------------------------------------------------------- A2 */

static void test_a2_idle_chain(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {
        {.start_sec = 0, .end_sec = 86400, .target_power_kw = -100.0}};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, &coord);
    iems_strategy_config_t cfg = chain_cfg();
    iems_coordinator_cycle_port_t port;
    port_init(&port, &cfg, &f.group);
    port.grid_s_kva = 800.0;

    tick(&coord, &port, 1000, 800.0, 0.0, 50.0, periods, 1);
    printf("A2 t=1000 cp=0 phase=%d target=%.6f has_ev=%d trigger_reason=idle\n",
           (int)f.ev.phase.phase, coord.target_ev_limit_kw, (int)coord.has_ev_limit);
    assert_int_equal(f.ev.phase.phase, IEMS_EV_PHASE_INACTIVE);
    assert_true(coord.has_ev_limit);
    assert_close(coord.target_ev_limit_kw, EV_MIN, "A2 idle min_limit 16");

    const iems_ev_hub_pile_in_t pile = negative_need_pile();
    hub_out_t hub;
    hub_run("A2 hub", &pile, 1, coord.target_ev_limit_kw, true, &hub);
    assert_close(hub.piles_out[0].need_kw, -8.0, "A2 assembled need -8");
    assert_close(hub.assigned[0], 1.0, "A2 base min fill");
    assert_true(hub.write[0]);
    assert_close(hub.value[0], 1.0, "A2 value is min fill");
    assert_close(hub.remaining, 15.0, "A2 remaining 16 - 1");
}

/* ------------------------------------------------------------------- A3 */

static void test_a3_control_off_chain(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {
        {.start_sec = 0, .end_sec = 86400, .target_power_kw = -100.0}};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, &coord);
    iems_strategy_config_t cfg = chain_cfg();
    iems_coordinator_cycle_port_t port;
    port_init(&port, &cfg, &f.group);
    port.grid_s_kva = 800.0;

    tick(&coord, &port, 1000, 800.0, 1.5, 19.0, periods, 1);
    tick(&coord, &port, 3000, 800.0, 1.5, 19.0, periods, 1);
    assert_int_equal(f.ev.phase.phase, IEMS_EV_PHASE_ACTIVE);
    assert_close(coord.target_ev_limit_kw, ACTIVE_LIMIT, "A3 ACTIVE limit");

    iems_ev_hub_pile_in_t piles[HUB_PILES];
    a1_piles(piles);
    hub_out_t wide, narrow;
    hub_run("A3 hub limit 200", piles, HUB_PILES, ACTIVE_LIMIT, false, &wide);
    hub_run("A3 hub limit 16", piles, HUB_PILES, EV_MIN, false, &narrow);
    assert_close(wide.assigned[0], 5.0, "A3 rated value0");
    assert_close(wide.value[1], 5.0, "A3 rated value1");
    assert_close(wide.value[2], 3.0, "A3 offline value");
    assert_false(wide.write[3]);
    assert_close(wide.remaining, 187.0, "A3 remaining 200 - 3 - 10");
    assert_close(narrow.remaining, 3.0, "A3 remaining 16 - 3 - 10");
    for (size_t i = 0; i < HUB_PILES; i++) {
        assert_int_equal(wide.write[i], narrow.write[i]);
        assert_close(wide.value[i], narrow.value[i], "A3 limit-free write surface");
    }
}

/* ------------------------------------------------------------------- A5 */

static void test_a5_channels_independent(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {
        {.start_sec = 0, .end_sec = 86400, .target_power_kw = -100.0}};
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, &coord);
    f.group.soc_keep = iems_soc_strategy(&f.soc, &g_soc_strategy_storage);
    f.group.pf = iems_pf_strategy(&f.pf);
    iems_strategy_config_t cfg = chain_cfg();
    iems_coordinator_cycle_port_t port;
    port_init(&port, &cfg, &f.group);
    port.grid_q_kvar = 300.0;
    port.grid_s_kva = 800.0;
    port.grid_pf = 0.9;

    /* t=1000: SOC pending edge, EV trigger latch. */
    tick(&coord, &port, 1000, 800.0, 1.5, 19.0, periods, 1);
    assert_int_equal(f.soc.state.status, IEMS_SOC_KEEP_STATUS_PENDING_ON);

    /* t=3000: 2000 ms pending elapsed -> SOC ACTIVE; fresh PF RUNNING tick;
     * EV trigger fires. One tick carries all three channels. */
    pf_running(&f);
    tick(&coord, &port, 3000, 800.0, 1.5, 19.0, periods, 1);
    printf("A5 t=3000 P=%.6f Q=%.6f EV=%.6f has_ev=%d phase=%d\n", coord.target_pcs_power_kw,
           coord.target_pcs_q_kvar, coord.target_ev_limit_kw, (int)coord.has_ev_limit,
           (int)f.ev.phase.phase);
    assert_close(coord.target_pcs_power_kw, -EV_CHARGE_KW, "A5 SOC P");
    assert_close(coord.target_pcs_q_kvar, 1.5, "A5 PF ramp 50 * 0.03");
    assert_true(coord.has_ev_limit);
    assert_close(coord.target_ev_limit_kw, ACTIVE_LIMIT, "A5 EV stays independent");
    assert_int_equal(f.ev.phase.phase, IEMS_EV_PHASE_ACTIVE);

    iems_ev_hub_pile_in_t piles[HUB_PILES];
    a1_piles(piles);
    hub_out_t hub;
    hub_run("A5 hub", piles, HUB_PILES, coord.target_ev_limit_kw, true, &hub);
    assert_a1_plan(&hub);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_a1_active_chain),
        cmocka_unit_test(test_a2_idle_chain),
        cmocka_unit_test(test_a3_control_off_chain),
        cmocka_unit_test(test_a5_channels_independent),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
