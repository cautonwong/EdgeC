/**
 * @file test_iems_coordinator_strategies.c
 * @brief P5-03b c4 behavior tests: coordinator strategy adapters and the
 *        one-call group helper.
 *
 * Expected values come from the ticket five-column spec and the module
 * contracts, not from a run of the implementation:
 * - economic: one iems_td_evaluate per call; TOU target, transformer clamp,
 *   SOC floor/ceiling gate, LIMIT demand = max(instant net, window) - limit.
 * - anti-reverse: the pre-migration coordinator PID formula
 *   (iems_microgrid_coordinator.c:166-197 before c4): dt 0.1 s, integral clamp
 *   +-500, pid = kp*e + ki*I + kd*(e-prev)/dt, pid >= e, P = desired - pid
 *   below the SOC ceiling, else keep P and curtail PV by (deadband - grid).
 * - group/helper: iems_strategy_group.h contract; helper adds exactly one
 *   group call and refuses NULL arguments without writing final.
 *
 * Each case prints its inputs, expected and actual value.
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
#include "iems_ev_strategy.h"
#include "iems_pf_strategy.h"
#include "iems_soc_strategy.h"

static iems_strategy_t g_soc_strategy_storage;

#define SEC(h, m) ((uint32_t)(h)*3600u + (uint32_t)(m)*60u)
#define EPS 1e-9
#define P_BIT ((uint32_t)IEMS_STRAT_OUT_PCS_P)
#define Q_BIT ((uint32_t)IEMS_STRAT_OUT_PCS_Q)
#define PV_BIT ((uint32_t)IEMS_STRAT_OUT_PV_LIMIT)
#define EV_BIT ((uint32_t)IEMS_STRAT_OUT_EV_LIMIT)
#define EV_MIN 16.0
#define EV_MAX 500.0

typedef struct {
    iems_coordinator_strategy_ctx_t ctx;
    iems_strategy_input_t in;
} fixture_t;

static void fixture_init(fixture_t *f, const iems_td_period_t *periods, size_t count) {
    memset(f, 0, sizeof *f);
    f->ctx.periods = periods;
    f->ctx.period_count = count;

    f->in.clock.ts_ms = 1234u;
    f->in.clock.minute_of_day = 12u * 60u;
    f->in.grid.p_kw = 100.0;
    f->in.grid.online = 1u;
    f->in.system.load_p_kw = 10.0;
    f->in.system.pv_p_kw = 0.0;
    f->in.system.ev_p_kw = 0.0;
    f->in.system.soc_pct = 50.0;
    f->in.system.all_online = 1u;

    f->in.limits.transformer_kva = 630.0;
    f->in.limits.demand_limit_kw = 500.0;
    f->in.limits.anti_reverse_kw = 5.0;
    f->in.limits.pcs_charge_max_kw = 630.0;
    f->in.limits.pcs_discharge_max_kw = 630.0;
    f->in.limits.soc_min_pct = 10.0;
    f->in.limits.soc_max_pct = 95.0;

    f->in.consumer_ctx = &f->ctx;
    f->in.auto_mode = true;
}

static iems_td_period_t period(uint32_t start_sec, uint32_t end_sec, double target_kw) {
    return (iems_td_period_t){.start_sec = start_sec,
                              .end_sec = end_sec,
                              .target_power_kw = target_kw,
                              .soc_min_pct = 0.0,
                              .soc_max_pct = 100.0,
                              .price_class = IEMS_TD_PRICE_NONE};
}

static void run_economic(iems_microgrid_coordinator_t *coord, fixture_t *f,
                         iems_strategy_output_t *out) {
    const iems_strategy_t *s = iems_coordinator_economic_strategy(coord);
    assert_non_null(s);
    memset(out, 0xAA, sizeof *out);
    iems_strategy_result_t rc = s->ops->step(s->self, &f->in, out);
    printf("economic minute=%u soc=%.1f load=%.1f -> rc=%d P=%.6f mask=0x%x reason=%s\n",
           (unsigned)f->in.clock.minute_of_day, f->in.system.soc_pct, f->in.system.load_p_kw,
           (int)rc, out->setpoints.pcs_p_kw, (unsigned)out->setpoints.valid_mask,
           out->reason ? out->reason : "(null)");
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out->result, IEMS_STRAT_OK);
    assert_int_equal(out->setpoints.valid_mask, P_BIT);
}

static iems_strategy_result_t apply_real(iems_microgrid_coordinator_t *coord, fixture_t *f) {
    iems_strategy_group_t group = {
        .soc_keep = NULL,
        .economic = iems_coordinator_economic_strategy(coord),
        .anti_rev = iems_coordinator_anti_rev_strategy(coord),
        .pf = NULL,
    };
    assert_non_null(group.economic);
    assert_non_null(group.anti_rev);
    return iems_coordinator_apply_group(coord, &group, &f->in, f->in.system.pv_p_kw);
}

static void test_economic_tou_target(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(8, 0), -100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.clock.minute_of_day = 2u * 60u; /* 02:00, inside the valley charge slot */

    iems_strategy_output_t out;
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, -100.0, EPS);
    assert_false(coord.is_demand_shaving_active);
}

static void test_economic_transformer_envelope(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), 1000.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    iems_strategy_output_t out;
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, 630.0, EPS);

    periods[0].target_power_kw = -1000.0;
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, -630.0, EPS);
}

static void test_economic_demand_limit(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 400.0);

    fixture_t f; /* no periods: demand is the whole decision */
    fixture_init(&f, NULL, 0);
    f.in.limits.demand_limit_kw = 400.0; /* the coordinator snapshot mirrors coord */
    f.in.system.load_p_kw = 550.0;
    f.in.system.soc_pct = 75.0;

    iems_strategy_output_t out;
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, 150.0, EPS); /* 550 - 400 */
    assert_true(coord.is_demand_shaving_active);
}

static void test_economic_soc_gate(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), -100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.system.soc_pct = 95.0; /* at the charge ceiling */

    iems_strategy_output_t out;
    iems_coordinator_init(&coord, 630.0, 500.0);
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, 0.0, EPS);

    periods[0].target_power_kw = 100.0;
    f.in.system.soc_pct = 10.0; /* at the discharge floor */
    iems_coordinator_init(&coord, 630.0, 500.0);
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, 0.0, EPS);
}

static void test_economic_invalid_clock_is_no_period(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), 100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.clock.minute_of_day = UINT16_MAX; /* coordinator's invalid clock sentinel */

    iems_strategy_output_t out;
    run_economic(&coord, &f, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, 0.0, EPS);
}

static void test_economic_no_context_idle(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);

    fixture_t f;
    fixture_init(&f, NULL, 0);
    f.in.consumer_ctx = NULL;

    const iems_strategy_t *s = iems_coordinator_economic_strategy(&coord);
    assert_non_null(s);
    iems_strategy_output_t out;
    memset(&out, 0xAA, sizeof out);
    assert_int_equal(s->ops->step(s->self, &f.in, &out), IEMS_STRAT_IDLE);
    assert_int_equal(out.result, IEMS_STRAT_IDLE);
    assert_int_equal(out.setpoints.valid_mask, 0u);
}

/* in->cfg is a strategy config, never the consumer context; garbage there
 * must not change the result. */
static void test_economic_cfg_is_not_context(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(8, 0), -100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.clock.minute_of_day = 2u * 60u;
    f.in.cfg = (const iems_strategy_config_t *)(const void *)&f;

    const iems_strategy_t *s = iems_coordinator_economic_strategy(&coord);
    assert_non_null(s);
    iems_strategy_output_t out;
    assert_int_equal(s->ops->step(s->self, &f.in, &out), IEMS_STRAT_OK);
    assert_float_equal(out.setpoints.pcs_p_kw, -100.0, EPS);

    f.in.consumer_ctx = NULL;
    assert_int_equal(s->ops->step(s->self, &f.in, &out), IEMS_STRAT_IDLE);
}

static void test_economic_bad_config(void **state) {    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);

    fixture_t f;
    fixture_init(&f, NULL, 1); /* count > 0 with a NULL table */
    const iems_strategy_t *s = iems_coordinator_economic_strategy(&coord);
    assert_non_null(s);
    iems_strategy_output_t out;
    assert_int_equal(s->ops->step(s->self, &f.in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(s->ops->step(NULL, &f.in, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(s->ops->step(s->self, NULL, &out), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(s->ops->step(s->self, &f.in, NULL), IEMS_STRAT_BAD_CONFIG);
}

static void run_anti_rev(iems_microgrid_coordinator_t *coord, fixture_t *f,
                         const iems_strategy_setpoints_t *desired, iems_strategy_output_t *out) {
    const iems_strategy_t *s = iems_coordinator_anti_rev_strategy(coord);
    assert_non_null(s);
    iems_strategy_input_t in = f->in;
    in.desired = desired;
    memset(out, 0xAA, sizeof *out);
    iems_strategy_result_t rc = s->ops->step(s->self, &in, out);
    printf("anti-rev grid=%.1f soc=%.1f pv=%.1f desired=%.1f -> rc=%d P=%.6f pv_limit=%.6f "
           "mask=0x%x active=%d\n",
           in.grid.p_kw, in.system.soc_pct, in.system.pv_p_kw, desired->pcs_p_kw, (int)rc,
           out->setpoints.pcs_p_kw, out->setpoints.pv_limit_kw,
           (unsigned)out->setpoints.valid_mask, (int)coord->is_anti_reverse_active);
    assert_int_equal(rc, IEMS_STRAT_OK);
    assert_int_equal(out->result, IEMS_STRAT_OK);
}

static void test_anti_rev_passthrough(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, NULL, 0);
    f.in.grid.p_kw = 100.0; /* above the 5 kW deadband */

    const iems_strategy_setpoints_t desired = {.valid_mask = P_BIT, .pcs_p_kw = 100.0};
    iems_strategy_output_t out;
    run_anti_rev(&coord, &f, &desired, &out);
    assert_float_equal(out.setpoints.pcs_p_kw, 100.0, EPS);
    assert_int_equal(out.setpoints.valid_mask, P_BIT);
    assert_false(coord.is_anti_reverse_active);
}

/* e = 5 - (-20) = 25; I = 25*0.1 = 2.5; D = (25-0)/0.1 = 250;
 * pid = 25 + 0.2*2.5 + 0.05*250 = 38 >= e; P = desired - 38. */
static double expected_pid_first(double desired_kw) {
    return desired_kw - 38.0;
}

/* Second active tick after one idle tick: I = 2.375 + 2.5 = 4.875;
 * pid = 25 + 0.2*4.875 + 0.05*250 = 38.475. */
static double expected_after_decay(void) {
    return 100.0 - 38.475;
}

static void test_anti_rev_charges_below_ceiling(void **state) {
    (void)state;
    fixture_t f;
    fixture_init(&f, NULL, 0);
    f.in.grid.p_kw = -20.0;
    f.in.system.soc_pct = 60.0; /* below the 95 ceiling: absorb with the battery */

    const double desireds[] = {100.0, -80.0, 0.0};
    for (size_t i = 0; i < sizeof(desireds) / sizeof(desireds[0]); i++) {
        iems_microgrid_coordinator_t coord;
        iems_coordinator_init(&coord, 630.0, 500.0);
        const iems_strategy_setpoints_t desired = {.valid_mask = P_BIT,
                                                   .pcs_p_kw = desireds[i]};
        iems_strategy_output_t out;
        run_anti_rev(&coord, &f, &desired, &out);
        assert_true(coord.is_anti_reverse_active);
        assert_float_equal(out.setpoints.pcs_p_kw, expected_pid_first(desireds[i]), EPS);
        assert_int_equal(out.setpoints.valid_mask, P_BIT); /* PV stays at full output */
    }
}

static void test_anti_rev_curtails_pv_at_ceiling(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, NULL, 0);
    f.in.grid.p_kw = -20.0;
    f.in.system.soc_pct = 96.0; /* at or above the ceiling: cannot absorb */
    f.in.system.pv_p_kw = 200.0;

    const iems_strategy_setpoints_t desired = {.valid_mask = P_BIT, .pcs_p_kw = 100.0};
    iems_strategy_output_t out;
    run_anti_rev(&coord, &f, &desired, &out);
    assert_true(coord.is_anti_reverse_active);
    assert_float_equal(out.setpoints.pcs_p_kw, 100.0, EPS);
    assert_int_equal(out.setpoints.valid_mask, P_BIT | PV_BIT);
    assert_float_equal(out.setpoints.pv_limit_kw, 175.0, EPS); /* 200 - (5 - (-20)) */
}

static void test_anti_rev_decays_when_idle_then_recharges(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, NULL, 0);
    const iems_strategy_setpoints_t desired = {.valid_mask = P_BIT, .pcs_p_kw = 100.0};
    iems_strategy_output_t out;

    f.in.grid.p_kw = -20.0;
    f.in.system.soc_pct = 60.0;
    run_anti_rev(&coord, &f, &desired, &out);
    assert_float_equal(coord.pid_integral, 2.5, EPS);
    assert_float_equal(coord.pid_prev_error, 25.0, EPS);

    f.in.grid.p_kw = 100.0; /* no reverse: reset D, decay I by 0.95 */
    run_anti_rev(&coord, &f, &desired, &out);
    assert_float_equal(coord.pid_integral, 2.375, EPS);
    assert_float_equal(coord.pid_prev_error, 0.0, EPS);
    assert_false(coord.is_anti_reverse_active);

    f.in.grid.p_kw = -20.0;
    run_anti_rev(&coord, &f, &desired, &out);
    /* I = 2.375 + 2.5 = 4.875; pid = 25 + 0.2*4.875 + 0.05*250 = 38.475 */
    assert_float_equal(coord.pid_integral, 4.875, EPS);
    assert_float_equal(out.setpoints.pcs_p_kw, expected_after_decay(), EPS);
}

static void test_anti_rev_bad_config(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, NULL, 0);
    const iems_strategy_t *s = iems_coordinator_anti_rev_strategy(&coord);
    assert_non_null(s);
    iems_strategy_output_t out;
    iems_strategy_input_t in = f.in;

    in.desired = NULL;
    assert_int_equal(s->ops->step(s->self, &in, &out), IEMS_STRAT_BAD_CONFIG);

    const iems_strategy_setpoints_t no_p = {.valid_mask = Q_BIT, .pcs_p_kw = 100.0};
    in.desired = &no_p;
    assert_int_equal(s->ops->step(s->self, &in, &out), IEMS_STRAT_BAD_CONFIG);

    in.desired = &no_p;
    assert_int_equal(s->ops->step(NULL, &in, &out), IEMS_STRAT_BAD_CONFIG);
    in.desired = NULL;
    assert_int_equal(s->ops->step(s->self, NULL, &out), IEMS_STRAT_BAD_CONFIG);
    in.desired = &no_p;
    assert_int_equal(s->ops->step(s->self, &in, NULL), IEMS_STRAT_BAD_CONFIG);
}

/* A4 matrix through the real group: P comes from economic, then the anti-rev
 * LIMIT either passes it, deepens charge, or curtails PV; Q is never touched
 * because the PF slot is NULL. */
static void test_group_matrix_real_adapters(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), 100.0)};

    struct {
        double grid_kw;
        double soc;
        double pv_kw;
        double expected_p;
        uint32_t expected_mask;
        double expected_pv_limit;
        bool active;
    } cases[] = {
        {100.0, 50.0, 0.0, 100.0, P_BIT, 0.0, false},
        {-20.0, 60.0, 0.0, expected_pid_first(100.0), P_BIT, 0.0, true},
        {-20.0, 96.0, 200.0, 100.0, P_BIT | PV_BIT, 175.0, true},
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        iems_microgrid_coordinator_t coord;
        iems_coordinator_init(&coord, 630.0, 500.0);
        fixture_t f;
        fixture_init(&f, periods, 1);
        f.in.grid.p_kw = cases[i].grid_kw;
        f.in.system.soc_pct = cases[i].soc;
        f.in.system.pv_p_kw = cases[i].pv_kw;

        iems_strategy_group_t group = {
            .soc_keep = NULL,
            .economic = iems_coordinator_economic_strategy(&coord),
            .anti_rev = iems_coordinator_anti_rev_strategy(&coord),
            .pf = NULL,
        };
        assert_non_null(group.economic);
        assert_non_null(group.anti_rev);
        iems_strategy_output_t final;
        iems_strategy_result_t rc = iems_strategy_group_step(&group, &f.in, &final);
        printf("matrix[%zu] grid=%.1f soc=%.1f pv=%.1f -> rc=%d P=%.6f mask=0x%x pv_limit=%.6f\n",
               i, cases[i].grid_kw, cases[i].soc, cases[i].pv_kw, (int)rc,
               final.setpoints.pcs_p_kw, (unsigned)final.setpoints.valid_mask,
               final.setpoints.pv_limit_kw);
        assert_int_equal(rc, IEMS_STRAT_OK);
        assert_float_equal(final.setpoints.pcs_p_kw, cases[i].expected_p, EPS);
        assert_int_equal(final.setpoints.valid_mask, cases[i].expected_mask);
        if (cases[i].expected_mask & PV_BIT) {
            assert_float_equal(final.setpoints.pv_limit_kw, cases[i].expected_pv_limit, EPS);
        }
        assert_int_equal(final.setpoints.pcs_q_kvar, 0.0);
        assert_int_equal(final.setpoints.valid_mask & Q_BIT, 0u);
        assert_int_equal(coord.is_anti_reverse_active, cases[i].active);
    }
}

/* C1 safety: SOC exactly at the ceiling must not deepen charge. A charge
 * period is gated to 0 by TD, so anti-rev must take the PV-curtail branch.
 * Mutant `soc < ceiling` -> `<=` commands -38 kW charge at full SOC. */
static void test_c1_anti_rev_at_soc_ceiling(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), -100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.system.soc_pct = 95.0;
    f.in.grid.p_kw = -20.0;
    f.in.system.pv_p_kw = 200.0;

    assert_int_equal(apply_real(&coord, &f), IEMS_STRAT_OK);
    printf("C1 soc=95 grid=-20 pv=200 -> P=%.6f pv_limit=%.6f active=%d\n",
           coord.target_pcs_power_kw, coord.target_pv_limit_kw,
           (int)coord.is_anti_reverse_active);
    assert_float_equal(coord.target_pcs_power_kw, 0.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 175.0, EPS);
    assert_true(coord.is_anti_reverse_active);
}

/* C2 PID floor: tick1 e=1, I=2.6, D=-240, raw pid=-10.48, floored to e=1,
 * so P=100-1=99. Deleting `if (pid_out < error)` gives 110.48. */
static void test_c2_pid_output_floor(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), 100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.system.soc_pct = 50.0;
    f.in.system.load_p_kw = 10.0;
    f.in.system.pv_p_kw = 0.0;
    f.in.grid.p_kw = -20.0;

    assert_int_equal(apply_real(&coord, &f), IEMS_STRAT_OK);
    assert_float_equal(coord.target_pcs_power_kw, 62.0, EPS);

    f.in.grid.p_kw = 4.0;
    assert_int_equal(apply_real(&coord, &f), IEMS_STRAT_OK);
    printf("C2 tick1 grid=4 -> P=%.6f integral=%.6f\n", coord.target_pcs_power_kw,
           coord.pid_integral);
    assert_float_equal(coord.pid_integral, 2.6, EPS);
    assert_float_equal(coord.target_pcs_power_kw, 99.0, EPS);
}

/* C3 deadband equality: grid == 5.0 is not reverse (strict <). Mutant `<` ->
 * `<=` activates the PID with e=0 and reports the flag. */
static void test_c3_deadband_equality_idle(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), 100.0)};

    fixture_t f;
    fixture_init(&f, periods, 1);
    f.in.system.soc_pct = 50.0;
    f.in.grid.p_kw = 5.0;

    assert_int_equal(apply_real(&coord, &f), IEMS_STRAT_OK);
    printf("C3 grid=5 -> P=%.6f active=%d integral=%.6f\n", coord.target_pcs_power_kw,
           (int)coord.is_anti_reverse_active, coord.pid_integral);
    assert_float_equal(coord.target_pcs_power_kw, 100.0, EPS);
    assert_false(coord.is_anti_reverse_active);
    assert_float_equal(coord.pid_integral, 0.0, EPS);
}

/* C4 EV term: demand net load is load + ev - pv. Tick1 net = 110, limit 100,
 * so the raise is 10. Dropping ev_p_kw gives 0. */
static void test_c4_demand_includes_ev(void **state) {
    (void)state;
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 100.0);

    assert_int_equal(
        iems_coordinator_evaluate_cycle_periods(&coord, 0.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0),
        0);
    assert_int_equal(
        iems_coordinator_evaluate_cycle_periods(&coord, 110.0, 0.0, 10.0, 100.0, 50.0, 12, 0,
                                                NULL, 0),
        0);
    printf("C4 grid=110 load=10 ev=100 -> P=%.6f demand=%d\n", coord.target_pcs_power_kw,
           (int)coord.is_demand_shaving_active);
    assert_float_equal(coord.target_pcs_power_kw, 10.0, EPS);
    assert_true(coord.is_demand_shaving_active);
}

/* ---- helper with fake strategies ------------------------------------- */

typedef struct {
    int calls;
    iems_strategy_result_t rc;
    iems_strategy_output_t reply;
    const iems_strategy_setpoints_t *desired;
    bool write_out_always; /* non-compliant strategy that writes out on non-OK */
    uint8_t grid_online;
    uint8_t all_online;
    uint8_t any_pcs_online;
    iems_strategy_input_t seen;
    bool captured;
} fake_strategy_t;

static iems_strategy_result_t fake_step(void *self, const iems_strategy_input_t *in,
                                        iems_strategy_output_t *out) {
    fake_strategy_t *fake = self;
    fake->calls++;
    fake->desired = in ? in->desired : NULL;
    if (in) {
        fake->grid_online = in->grid.online;
        fake->all_online = in->system.all_online;
        fake->any_pcs_online = in->system.any_pcs_online;
        fake->seen = *in;
        fake->captured = true;
    }
    if (fake->rc == IEMS_STRAT_OK || fake->write_out_always) *out = fake->reply;
    return fake->rc;
}

static const iems_strategy_ops_t FAKE_OPS = {.step = fake_step};

static iems_strategy_t make_fake(fake_strategy_t *fake, iems_strategy_kind_t kind,
                                 iems_strategy_role_t role) {
    iems_strategy_t s;
    memset(&s, 0, sizeof s);
    s.ops = &FAKE_OPS;
    s.kind = kind;
    s.role = role;
    s.self = fake;
    return s;
}

static void test_helper_one_group_call(void **state) {
    (void)state;
    fake_strategy_t eco = {.rc = IEMS_STRAT_OK,
                           .reply = {.result = IEMS_STRAT_OK,
                                     .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 100.0}}};
    fake_strategy_t anti = {.rc = IEMS_STRAT_OK,
                            .reply = {.result = IEMS_STRAT_OK,
                                      .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 80.0}}};
    iems_strategy_t econ_t = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_t = make_fake(&anti, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = &econ_t, .anti_rev = &anti_t, .pf = NULL};

    iems_strategy_input_t in;
    memset(&in, 0, sizeof in);
    iems_strategy_output_t final;
    assert_int_equal(iems_coordinator_group_step(&group, &in, &final), IEMS_STRAT_OK);
    assert_int_equal(eco.calls, 1);
    assert_int_equal(anti.calls, 1);
    assert_float_equal(final.setpoints.pcs_p_kw, 80.0, EPS);
    assert_non_null(anti.desired);
    assert_float_equal(anti.desired->pcs_p_kw, 100.0, EPS);
}

static void test_helper_economic_non_ok_has_no_p(void **state) {
    (void)state;
    fake_strategy_t eco = {.rc = IEMS_STRAT_IDLE};
    fake_strategy_t anti = {.rc = IEMS_STRAT_OK,
                            .reply = {.result = IEMS_STRAT_OK,
                                      .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 80.0}}};
    iems_strategy_t econ_t = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t anti_t = make_fake(&anti, IEMS_STRAT_ANTI_REVERSE, IEMS_STRAT_ROLE_LIMIT);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = &econ_t, .anti_rev = &anti_t, .pf = NULL};

    iems_strategy_input_t in;
    memset(&in, 0, sizeof in);
    iems_strategy_output_t final;
    assert_int_equal(iems_coordinator_group_step(&group, &in, &final), IEMS_STRAT_IDLE);
    assert_int_equal(eco.calls, 1);
    assert_int_equal(anti.calls, 0);
    assert_int_equal(final.setpoints.valid_mask & P_BIT, 0u);

    eco.rc = IEMS_STRAT_BAD_CONFIG;
    assert_int_equal(iems_coordinator_group_step(&group, &in, &final), IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(eco.calls, 2);
    assert_int_equal(anti.calls, 0);
    assert_int_equal(final.setpoints.valid_mask & P_BIT, 0u);
}

static void test_helper_null_args_do_not_write_final(void **state) {
    (void)state;
    fake_strategy_t eco = {.rc = IEMS_STRAT_OK};
    iems_strategy_t econ_t = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = &econ_t, .anti_rev = NULL, .pf = NULL};
    iems_strategy_input_t in;
    memset(&in, 0, sizeof in);

    iems_strategy_output_t final;
    memset(&final, 0x5A, sizeof final);
    iems_strategy_output_t before = final;
    assert_int_equal(iems_coordinator_group_step(NULL, &in, &final), IEMS_STRAT_BAD_CONFIG);
    assert_memory_equal(&before, &final, sizeof final);
    assert_int_equal(iems_coordinator_group_step(&group, NULL, &final), IEMS_STRAT_BAD_CONFIG);
    assert_memory_equal(&before, &final, sizeof final);
    assert_int_equal(iems_coordinator_group_step(&group, &in, NULL), IEMS_STRAT_BAD_CONFIG);
}

/* C5 adoption mapping: a non-OK group still maps by bit from the zeroed
 * final. P has no bit -> previous kept; PV bit absent -> pv_kw fallback; Q
 * and EV are cleared because their bits are absent. */
static void test_c5_apply_group_maps_bits_on_non_ok(void **state) {
    (void)state;
    fake_strategy_t eco = {
        .rc = IEMS_STRAT_BAD_CONFIG,
        .write_out_always = true,
        .reply = {
            .result = IEMS_STRAT_OK,
            .setpoints = {.valid_mask = P_BIT | PV_BIT, .pcs_p_kw = 999.0, .pv_limit_kw = 777.0}}};
    iems_strategy_t econ_t = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = &econ_t, .anti_rev = NULL, .pf = NULL};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    coord.target_pv_limit_kw = 6.0;
    coord.target_pcs_q_kvar = 9.0;
    coord.target_ev_limit_kw = 8.0;
    coord.has_ev_limit = true;
    fixture_t f;
    fixture_init(&f, NULL, 0);

    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 7.0),
                     IEMS_STRAT_BAD_CONFIG);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 7.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 0.0, EPS);
    assert_float_equal(coord.target_ev_limit_kw, 0.0, EPS);
    assert_false(coord.has_ev_limit);

    eco.rc = IEMS_STRAT_IDLE;
    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 7.0), IEMS_STRAT_IDLE);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 7.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 0.0, EPS);
    assert_false(coord.has_ev_limit);
}

/* C6 one call: the adoption helper calls the group exactly once per apply. */
static void test_c6_apply_group_calls_once(void **state) {
    (void)state;
    fake_strategy_t eco = {.rc = IEMS_STRAT_OK,
                           .reply = {.result = IEMS_STRAT_OK,
                                     .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 100.0}}};
    iems_strategy_t econ_t = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = &econ_t, .anti_rev = NULL, .pf = NULL};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    fixture_t f;
    fixture_init(&f, NULL, 0);

    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 0.0), IEMS_STRAT_OK);
    assert_int_equal(eco.calls, 1);
    assert_float_equal(coord.target_pcs_power_kw, 100.0, EPS);
}

/* Coordinator keeps rejecting an invalid clock (hour > 23 or minute > 59) as
 * "no period" (old iems_td_second_of_day returns UINT32_MAX), so a 00:00-08:00
 * charge slot must not match at 24:00 or 00:60. */
static void test_coordinator_invalid_clock_no_period(void **state) {
    (void)state;
    iems_tou_planner_t planner;
    iems_coordinator_setup_default_tou(&planner);

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    assert_int_equal(iems_coordinator_evaluate_cycle(&coord, 100.0, 0.0, 10.0, 0.0, 50.0, 24,
                                                     0, &planner),
                     0);
    assert_float_equal(coord.target_pcs_power_kw, 0.0, EPS);

    iems_coordinator_init(&coord, 630.0, 500.0);
    assert_int_equal(iems_coordinator_evaluate_cycle(&coord, 100.0, 0.0, 10.0, 0.0, 50.0, 0, 60,
                                                     &planner),
                     0);
    assert_float_equal(coord.target_pcs_power_kw, 0.0, EPS);
}

/* ---- P5-03b c8: coordinator port entry ------------------------------- */

/* One cfg carries all three adapter families (SOC A2, PF A3, EV A3). A
 * struct, not a union, so the same object drives every slot in one tick. */
static iems_strategy_config_t port_full_cfg(void) {
    iems_strategy_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.u.soc_keep.enable = true;
    cfg.u.soc_keep.active_soc = 20.0;
    cfg.u.soc_keep.inactive_soc = 25.0;
    cfg.u.soc_keep.charge_kw = 10.0;
    cfg.u.soc_keep.debounce_ms = 3000;
    cfg.u.pf.pf_target = 0.97;
    cfg.u.pf.deadband = 0.02;
    cfg.u.pf.p_min_kw = 2.5;
    cfg.u.pf.cycle_s = 2;
    cfg.u.pf.start_delay_s = 2;
    cfg.u.pf.hold_s = 3;
    cfg.u.pf.reactive_mode = 1;
    cfg.u.ev.enable = true;
    cfg.u.ev.max_load_kw = 1200.0;
    cfg.u.ev.overload_start_kw = 600.0;
    return cfg;
}

typedef struct {
    iems_pf_strategy_ctx_t ctx;
    iems_pf_alloc_unit_t unit;
    iems_pf_alloc_out_t out;
} pf_golden_t;

static void pf_golden_init(pf_golden_t *f) {
    memset(f, 0, sizeof *f);
    f->ctx.enabled = true;
    f->ctx.q_avail_kvar = 50.0;
    f->ctx.units = &f->unit;
    f->ctx.unit_count = 1;
    f->ctx.out_units = &f->out;
    f->unit = (iems_pf_alloc_unit_t){
        .weight = 1.0, .p_max_kw = 100.0, .p_cur_kw = 0.0, .eligible = true, .failed = false};
}

static void pf_golden_standby(pf_golden_t *f, double q_last) {
    f->ctx.core.decision.state = IEMS_PF_STATE_STANDBY;
    f->ctx.core.cycle.gain = iems_pf_gain_state_init();
    f->ctx.core.cycle.q_last_cmd = q_last;
}

/* PF adapter A3 prewarm: RUNNING, no gain identification, gate open. */
static void pf_golden_running(pf_golden_t *f) {
    pf_golden_standby(f, 0.0);
    f->ctx.core.decision.state = IEMS_PF_STATE_RUNNING;
    f->ctx.core.cycle.q_cmd_model = 0.0;
    f->ctx.core.cycle.q_last_cmd = 0.0;
    f->ctx.core.cycle.q_cmd_model_prev = 0.0;
    f->ctx.core.cycle.q_pcc_prev_eval = 0.0;
    f->ctx.core.cycle.gain_id_ready = false;
    f->ctx.core.cycle.skip_overshoot = true;
    f->ctx.core.cycle.gate.hold_since_s = 0;
}

/* EV adapter fixture from test_iems_ev_strategy.c. */
static void ev_golden_init(iems_ev_strategy_ctx_t *ctx) {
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

typedef struct {
    iems_soc_strategy_ctx_t soc;
    pf_golden_t pf;
    iems_ev_strategy_ctx_t ev;
    iems_strategy_group_t group;
    iems_coordinator_strategy_ctx_t ctx;
} five_slot_t;

static void five_slot_init(five_slot_t *f, iems_microgrid_coordinator_t *coord,
                           const iems_td_period_t *periods, size_t count) {
    memset(f, 0, sizeof *f);
    f->ctx.periods = periods;
    f->ctx.period_count = count;
    pf_golden_init(&f->pf);
    ev_golden_init(&f->ev);
    f->group.soc_keep = iems_soc_strategy(&f->soc, &g_soc_strategy_storage);
    f->group.economic = iems_coordinator_economic_strategy(coord);
    f->group.anti_rev = iems_coordinator_anti_rev_strategy(coord);
    f->group.pf = iems_pf_strategy(&f->pf.ctx);
    f->group.ev = iems_ev_strategy(&f->ev);
}

/* A1: the old entry and the port entry with port == NULL are the same call. */
static void test_c8_a1_port_null_matches_old(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), 100.0)};
    iems_microgrid_coordinator_t old_coord;
    iems_microgrid_coordinator_t port_coord;
    iems_coordinator_init(&old_coord, 630.0, 500.0);
    iems_coordinator_init(&port_coord, 630.0, 500.0);

    int rc_old = iems_coordinator_evaluate_cycle_periods(&old_coord, 100.0, 0.0, 10.0, 0.0, 50.0,
                                                         12, 0, periods, 1);
    int rc_port = iems_coordinator_evaluate_cycle_periods_port(&port_coord, 100.0, 0.0, 10.0, 0.0,
                                                               50.0, 12, 0, periods, 1, NULL);
    printf("A1 old rc=%d port rc=%d P=%.6f PV=%.6f Q=%.6f EV=%.6f has_ev=%d\n", rc_old, rc_port,
           port_coord.target_pcs_power_kw, port_coord.target_pv_limit_kw,
           port_coord.target_pcs_q_kvar, port_coord.target_ev_limit_kw,
           (int)port_coord.has_ev_limit);
    assert_int_equal(rc_old, 0);
    assert_int_equal(rc_port, 0);
    assert_memory_equal(&old_coord, &port_coord, sizeof old_coord);
    assert_float_equal(port_coord.target_pcs_q_kvar, 0.0, EPS);
    assert_float_equal(port_coord.target_ev_limit_kw, 0.0, EPS);
    assert_false(port_coord.has_ev_limit);
}

/* A2: one cfg drives all five real slots for the whole sequence. The config
 * holds SOC, PF and EV families at once, so each adapter reads its own fields
 * from the same object on every tick. Tick table and expectations:
 *   t=100   soc 96, grid -20, pv 200 -> anti-rev PV 200 - (5 - (-20)) = 175
 *   t=500   soc 50 -> SOC idle
 *   t=1000  soc 19, ev 1.5 -> SOC pending (starts at 1000), EV waiting 0
 *   t=3000  soc 19, ev 1.5, grid 800 -> EV ACTIVE (1200 - 800) * 1 = 400
 *   t=3999  soc 19 -> SOC still PENDING (2999 of 3000 ms), economic P = -100
 *   t=4000  soc 19 -> SOC ACTIVE P = -charge = -10, EV still 400
 *   t=10000 soc 19, grid 100 q 30 pf 0.9 -> PF A3 Q = 50 * 0.03 = 1.5,
 *           SOC still -10
 * The PF ctx is reset to the A3 fixture before its golden tick; ctx is
 * caller-owned, cfg is not swapped. */
static void test_c8_a2_single_cfg_five_slots(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), -100.0)};
    iems_strategy_config_t cfg = port_full_cfg();
    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    five_slot_t f;
    five_slot_init(&f, &coord, periods, 1);
    pf_golden_running(&f.pf);

    iems_coordinator_cycle_port_t port;
    memset(&port, 0, sizeof port);
    port.grid_q_kvar = 30.0;
    port.grid_s_kva = 800.0;
    port.grid_pf = 0.9;
    port.grid_online = true;
    port.all_online = true;
    port.any_pcs_online = true;
    port.cfg = &cfg;
    port.group = &f.group;

    port.now_ms = 100;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, -20.0, 200.0, 10.0,
                                                                  0.0, 96.0, 12, 0, periods, 1,
                                                                  &port),
                     0);
    printf("A2 t=100 anti-rev -> PV=%.6f P=%.6f\n", coord.target_pv_limit_kw,
           coord.target_pcs_power_kw);
    assert_float_equal(coord.target_pv_limit_kw, 175.0, EPS);

    port.now_ms = 500;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 800.0, 0.0, 0.0, 0.0,
                                                                  50.0, 12, 0, periods, 1, &port),
                     0);

    port.now_ms = 1000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 800.0, 0.0, 0.0, 1.5,
                                                                  19.0, 12, 0, periods, 1, &port),
                     0);
    assert_float_equal(coord.target_ev_limit_kw, 0.0, EPS);

    port.now_ms = 3000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 800.0, 0.0, 0.0, 1.5,
                                                                  19.0, 12, 0, periods, 1, &port),
                     0);
    printf("A2 t=3000 EV -> EV=%.6f has_ev=%d\n", coord.target_ev_limit_kw,
           (int)coord.has_ev_limit);
    assert_float_equal(coord.target_ev_limit_kw, 400.0, EPS);
    assert_true(coord.has_ev_limit);

    port.now_ms = 3999;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 800.0, 0.0, 0.0, 1.5,
                                                                  19.0, 12, 0, periods, 1, &port),
                     0);
    printf("A2 t=3999 pending -> P=%.6f\n", coord.target_pcs_power_kw);
    assert_float_equal(coord.target_pcs_power_kw, -100.0, EPS);

    port.now_ms = 4000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 800.0, 0.0, 0.0, 1.5,
                                                                  19.0, 12, 0, periods, 1, &port),
                     0);
    printf("A2 t=4000 SOC+EV -> P=%.6f EV=%.6f has_ev=%d\n", coord.target_pcs_power_kw,
           coord.target_ev_limit_kw, (int)coord.has_ev_limit);
    assert_float_equal(coord.target_pcs_power_kw, -10.0, EPS);
    assert_float_equal(coord.target_ev_limit_kw, 400.0, EPS);
    assert_true(coord.has_ev_limit);

    pf_golden_init(&f.pf);
    pf_golden_running(&f.pf);
    port.now_ms = 10000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 0.0, 0.0, 0.0,
                                                                  19.0, 12, 0, periods, 1, &port),
                     0);
    printf("A2 t=10000 SOC+PF -> P=%.6f Q=%.6f EV=%.6f has_ev=%d PV=%.6f\n",
           coord.target_pcs_power_kw, coord.target_pcs_q_kvar, coord.target_ev_limit_kw,
           (int)coord.has_ev_limit, coord.target_pv_limit_kw);
    assert_float_equal(coord.target_pcs_power_kw, -10.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 1.5, EPS);
}

/* A3: cfg present, group NULL -> the coordinator's two default slots run and
 * the snapshot matches the old entry byte for byte; Q/EV stay off. */
static void test_c8_a3_cfg_with_default_group(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {period(SEC(2, 0), SEC(8, 0), -100.0)};
    iems_strategy_config_t cfg = port_full_cfg();
    iems_microgrid_coordinator_t old_coord;
    iems_microgrid_coordinator_t port_coord;
    iems_coordinator_init(&old_coord, 630.0, 500.0);
    iems_coordinator_init(&port_coord, 630.0, 500.0);

    assert_int_equal(iems_coordinator_evaluate_cycle_periods(&old_coord, 100.0, 0.0, 10.0, 0.0,
                                                             50.0, 2, 0, periods, 1),
                     0);

    iems_coordinator_cycle_port_t port;
    memset(&port, 0, sizeof port);
    port.now_ms = 1000;
    port.grid_q_kvar = 30.0;
    port.grid_pf = 0.9;
    port.grid_online = true;
    port.all_online = true;
    port.cfg = &cfg;
    port.group = NULL;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &port_coord, 100.0, 0.0, 10.0, 0.0, 50.0, 2, 0, periods, 1, &port),
                     0);
    printf("A3 cfg+group NULL -> P=%.6f PV=%.6f Q=%.6f EV=%.6f has_ev=%d\n",
           port_coord.target_pcs_power_kw, port_coord.target_pv_limit_kw,
           port_coord.target_pcs_q_kvar, port_coord.target_ev_limit_kw,
           (int)port_coord.has_ev_limit);
    assert_memory_equal(&old_coord, &port_coord, sizeof old_coord);
    assert_float_equal(port_coord.target_pcs_power_kw, -100.0, EPS);
    assert_float_equal(port_coord.target_pcs_q_kvar, 0.0, EPS);
    assert_false(port_coord.has_ev_limit);
}

/* A4: aliased group (ev == pf) -> group BAD_CONFIG with zeroed final and zero
 * calls; evaluate still returns 0, keeps P, falls PV back to pv_kw, clears
 * Q/EV. */
static void test_c8_a4_alias_group_maps_fallback(void **state) {
    (void)state;
    fake_strategy_t fake = {
        .rc = IEMS_STRAT_OK,
        .reply = {.result = IEMS_STRAT_OK, .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 10.0}}};
    iems_strategy_t s = make_fake(&fake, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = NULL, .anti_rev = NULL, .pf = &s, .ev = &s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    coord.target_pv_limit_kw = 6.0;

    iems_coordinator_cycle_port_t port;
    memset(&port, 0, sizeof port);
    port.now_ms = 1000;
    port.cfg = NULL; /* the alias rejection is the only fault in this vector */
    port.group = &group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 7.0, 0.0, 0.0,
                                                                  50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("A4 alias ev==pf -> rc=0 calls=%d P=%.6f PV=%.6f Q=%.6f EV=%.6f has_ev=%d\n", fake.calls,
           coord.target_pcs_power_kw, coord.target_pv_limit_kw, coord.target_pcs_q_kvar,
           coord.target_ev_limit_kw, (int)coord.has_ev_limit);
    assert_int_equal(fake.calls, 0);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 7.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 0.0, EPS);
    assert_false(coord.has_ev_limit);
}

/* A5: cfg + now_ms == 0 is rejected before coord/group; a NULL period table
 * with count > 0 keeps the old rejection. Both leave coord untouched and call
 * no slot. A cfg-free now_ms 0 stays the old path. */
static void test_c8_a5_port_guards(void **state) {
    (void)state;
    iems_strategy_config_t cfg = port_full_cfg();
    fake_strategy_t fake = {
        .rc = IEMS_STRAT_OK,
        .reply = {.result = IEMS_STRAT_OK, .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 10.0}}};
    iems_strategy_t s = make_fake(&fake, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {.soc_keep = NULL, .economic = &s, .anti_rev = NULL, .pf = NULL};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    iems_microgrid_coordinator_t before = coord;

    iems_coordinator_cycle_port_t port;
    memset(&port, 0, sizeof port);
    port.now_ms = 0;
    port.cfg = &cfg;
    port.group = &group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 7.0, 0.0, 0.0,
                                                                  50.0, 12, 0, NULL, 0, &port),
                     -1);
    assert_memory_equal(&coord, &before, sizeof coord);
    assert_int_equal(fake.calls, 0);

    port.now_ms = 1000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 7.0, 0.0, 0.0,
                                                                  50.0, 12, 0, NULL, 1, &port),
                     -1);
    assert_memory_equal(&coord, &before, sizeof coord);
    assert_int_equal(fake.calls, 0);

    port.now_ms = 0;
    port.cfg = NULL;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 7.0, 0.0, 0.0,
                                                                  50.0, 12, 0, NULL, 0, &port),
                     0);
    assert_int_equal(fake.calls, 1);
}

/* A6: the Q/EV valid bit is the gate. The same OK replies write 42/77 with no
 * bit first (both cleared), then with the bit (both adopted). */
static void test_c8_a6_bit_gates_value(void **state) {
    (void)state;
    fake_strategy_t eco = {
        .rc = IEMS_STRAT_OK,
        .reply = {.result = IEMS_STRAT_OK, .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 10.0}}};
    fake_strategy_t pf = {
        .rc = IEMS_STRAT_OK,
        .reply = {.result = IEMS_STRAT_OK, .setpoints = {.valid_mask = 0u, .pcs_q_kvar = 42.0}}};
    fake_strategy_t ev = {
        .rc = IEMS_STRAT_OK,
        .reply = {.result = IEMS_STRAT_OK, .setpoints = {.valid_mask = 0u, .ev_limit_kw = 77.0}}};
    iems_strategy_t eco_s = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t pf_s = make_fake(&pf, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t ev_s = make_fake(&ev, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {.economic = &eco_s, .pf = &pf_s, .ev = &ev_s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_cycle_port_t port;
    memset(&port, 0, sizeof port);
    port.group = &group;

    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 7.0, 0.0, 0.0,
                                                                  50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("A6 no Q/EV bits, values 42/77 -> P=%.6f Q=%.6f EV=%.6f has_ev=%d\n",
           coord.target_pcs_power_kw, coord.target_pcs_q_kvar, coord.target_ev_limit_kw,
           (int)coord.has_ev_limit);
    assert_float_equal(coord.target_pcs_power_kw, 10.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 0.0, EPS);
    assert_float_equal(coord.target_ev_limit_kw, 0.0, EPS);
    assert_false(coord.has_ev_limit);

    pf.reply.setpoints.valid_mask = Q_BIT;
    ev.reply.setpoints.valid_mask = EV_BIT;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(&coord, 100.0, 7.0, 0.0, 0.0,
                                                                  50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("A6 with Q/EV bits, values 42/77 -> Q=%.6f EV=%.6f has_ev=%d\n",
           coord.target_pcs_q_kvar, coord.target_ev_limit_kw, (int)coord.has_ev_limit);
    assert_float_equal(coord.target_pcs_q_kvar, 42.0, EPS);
    assert_float_equal(coord.target_ev_limit_kw, 77.0, EPS);
    assert_true(coord.has_ev_limit);
}


/* Review 1: a non-OK P channel does not suppress the independent Q/EV
 * channels. P keeps its previous target, PV falls back to pv_kw, Q/EV map,
 * and last_group_result carries the P failure. */
static void test_c8_non_ok_p_maps_q_ev(void **state) {
    (void)state;
    fake_strategy_t eco = {.rc = IEMS_STRAT_BAD_CONFIG,
                           .write_out_always = true,
                           .reply = {.result = IEMS_STRAT_OK,
                                     .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 999.0}}};
    fake_strategy_t pf = {.rc = IEMS_STRAT_OK,
                          .reply = {.result = IEMS_STRAT_OK,
                                    .setpoints = {.valid_mask = Q_BIT, .pcs_q_kvar = 42.0}}};
    fake_strategy_t ev = {.rc = IEMS_STRAT_OK,
                          .reply = {.result = IEMS_STRAT_OK,
                                    .setpoints = {.valid_mask = EV_BIT, .ev_limit_kw = 77.0}}};
    iems_strategy_t eco_s = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t pf_s = make_fake(&pf, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t ev_s = make_fake(&ev, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {.economic = &eco_s, .pf = &pf_s, .ev = &ev_s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    coord.target_pv_limit_kw = 6.0;
    fixture_t f;
    fixture_init(&f, NULL, 0);

    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 7.0),
                     IEMS_STRAT_BAD_CONFIG);
    printf("c8 non-OK P -> P=%.6f PV=%.6f Q=%.6f EV=%.6f has_ev=%d last=%d\n",
           coord.target_pcs_power_kw, coord.target_pv_limit_kw, coord.target_pcs_q_kvar,
           coord.target_ev_limit_kw, (int)coord.has_ev_limit, (int)coord.last_group_result);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 7.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 42.0, EPS);
    assert_float_equal(coord.target_ev_limit_kw, 77.0, EPS);
    assert_true(coord.has_ev_limit);
    assert_int_equal(coord.last_group_result, IEMS_STRAT_BAD_CONFIG);
}

/* Review 2: a caller group replaces both default slots. With only PF and EV
 * there is no P source, so P keeps its previous target while Q/EV update; the
 * port entry still returns 0 and records the group IDLE. */
static void test_c8_partial_group_keeps_p(void **state) {
    (void)state;
    fake_strategy_t pf = {.rc = IEMS_STRAT_OK,
                          .reply = {.result = IEMS_STRAT_OK,
                                    .setpoints = {.valid_mask = Q_BIT, .pcs_q_kvar = 42.0}}};
    fake_strategy_t ev = {.rc = IEMS_STRAT_OK,
                          .reply = {.result = IEMS_STRAT_OK,
                                    .setpoints = {.valid_mask = EV_BIT, .ev_limit_kw = 77.0}}};
    iems_strategy_t pf_s = make_fake(&pf, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_t ev_s = make_fake(&ev, IEMS_STRAT_EV_CAPACITY, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {.pf = &pf_s, .ev = &ev_s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    coord.target_pv_limit_kw = 6.0;

    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.group = &group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 7.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c8 partial group -> P=%.6f PV=%.6f Q=%.6f EV=%.6f has_ev=%d last=%d\n",
           coord.target_pcs_power_kw, coord.target_pv_limit_kw, coord.target_pcs_q_kvar,
           coord.target_ev_limit_kw, (int)coord.has_ev_limit, (int)coord.last_group_result);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 7.0, EPS);
    assert_float_equal(coord.target_pcs_q_kvar, 42.0, EPS);
    assert_float_equal(coord.target_ev_limit_kw, 77.0, EPS);
    assert_true(coord.has_ev_limit);
    assert_int_equal(coord.last_group_result, IEMS_STRAT_IDLE);
}

/* Review 3: a zeroed port means offline, not "unset". PF enters FAULT and
 * publishes Q=0 with the static "pf:fault" reason; the INIT macro starts
 * online and keeps PF out of FAULT. */
static void test_c8_zero_port_is_offline(void **state) {
    (void)state;
    iems_strategy_config_t cfg = port_full_cfg();

    pf_golden_t pf_raw;
    pf_golden_init(&pf_raw);
    iems_microgrid_coordinator_t raw;
    iems_coordinator_init(&raw, 630.0, 500.0);
    iems_strategy_group_t raw_group = {.pf = iems_pf_strategy(&pf_raw.ctx)};
    iems_coordinator_cycle_port_t zero;
    memset(&zero, 0, sizeof zero);
    zero.now_ms = 1000;
    zero.cfg = &cfg;
    zero.group = &raw_group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &raw, 100.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &zero),
                     0);
    printf("c8 zero port -> pf_state=%d Q=%.6f last=%d\n", (int)pf_raw.ctx.core.decision.state,
           raw.target_pcs_q_kvar, (int)raw.last_group_result);
    assert_int_equal(pf_raw.ctx.core.decision.state, IEMS_PF_STATE_FAULT);
    assert_float_equal(raw.target_pcs_q_kvar, 0.0, EPS);
    assert_int_equal(raw.last_group_result, IEMS_STRAT_IDLE);

    iems_strategy_input_t in;
    memset(&in, 0, sizeof in);
    in.clock.ts_ms = 1000;
    in.cfg = &cfg;
    in.auto_mode = true;
    in.grid.online = 0;
    pf_golden_t pf_reason;
    pf_golden_init(&pf_reason);
    const iems_strategy_t *s = iems_pf_strategy(&pf_reason.ctx);
    iems_strategy_output_t out;
    assert_int_equal(s->ops->step(s->self, &in, &out), IEMS_STRAT_OK);
    assert_string_equal(out.reason, "pf:fault");
    assert_int_equal(out.setpoints.valid_mask, Q_BIT);
    assert_float_equal(out.setpoints.pcs_q_kvar, 0.0, EPS);

    pf_golden_t pf_live;
    pf_golden_init(&pf_live);
    iems_microgrid_coordinator_t live;
    iems_coordinator_init(&live, 630.0, 500.0);
    iems_strategy_group_t live_group = {.pf = iems_pf_strategy(&pf_live.ctx)};
    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.now_ms = 1000;
    port.cfg = &cfg;
    port.group = &live_group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &live, 100.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c8 INIT port -> pf_state=%d last=%d\n", (int)pf_live.ctx.core.decision.state,
           (int)live.last_group_result);
    assert_int_not_equal(pf_live.ctx.core.decision.state, IEMS_PF_STATE_FAULT);
    assert_int_equal(live.last_group_result, IEMS_STRAT_IDLE);
}

/* Review 4: the group result is visible on the coord. init is IDLE; an OK
 * group writes OK; a NULL group argument writes BAD_CONFIG; an alias-rejected
 * port tick returns 0 but records BAD_CONFIG. */
static void test_c8_last_group_result(void **state) {
    (void)state;
    fake_strategy_t eco = {.rc = IEMS_STRAT_OK,
                           .reply = {.result = IEMS_STRAT_OK,
                                     .setpoints = {.valid_mask = P_BIT, .pcs_p_kw = 10.0}}};
    iems_strategy_t eco_s = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {.economic = &eco_s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    assert_int_equal(coord.last_group_result, IEMS_STRAT_IDLE);

    fixture_t f;
    fixture_init(&f, NULL, 0);
    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 0.0), IEMS_STRAT_OK);
    assert_int_equal(coord.last_group_result, IEMS_STRAT_OK);

    assert_int_equal(iems_coordinator_apply_group(&coord, NULL, &f.in, 0.0),
                     IEMS_STRAT_BAD_CONFIG);
    assert_int_equal(coord.last_group_result, IEMS_STRAT_BAD_CONFIG);

    fake_strategy_t alias = {.rc = IEMS_STRAT_OK};
    iems_strategy_t alias_s = make_fake(&alias, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t alias_group = {.pf = &alias_s, .ev = &alias_s};
    iems_microgrid_coordinator_t alias_coord;
    iems_coordinator_init(&alias_coord, 630.0, 500.0);
    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.group = &alias_group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &alias_coord, 100.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c8 last result: init=IDLE ok=%d alias=%d\n", (int)coord.last_group_result,
           (int)alias_coord.last_group_result);
    assert_int_equal(alias_coord.last_group_result, IEMS_STRAT_BAD_CONFIG);
}

/* Review 5: the SOC adapter forwards cfg debounce. A non-default 1000 ms makes
 * the boundary observable: 1999 is still PENDING (economic P=-100), 2000 is
 * ACTIVE (P=-10). */
static void test_c8_soc_debounce_forwarded(void **state) {
    (void)state;
    const iems_td_period_t periods[] = {period(SEC(0, 0), SEC(24, 0), -100.0)};
    iems_strategy_config_t cfg = port_full_cfg();
    cfg.u.soc_keep.debounce_ms = 1000;

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_soc_strategy_ctx_t soc;
    memset(&soc, 0, sizeof soc);
    iems_strategy_group_t group = {
        .soc_keep = iems_soc_strategy(&soc, &g_soc_strategy_storage),
        .economic = iems_coordinator_economic_strategy(&coord),
        .anti_rev = iems_coordinator_anti_rev_strategy(&coord),
    };
    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.cfg = &cfg;
    port.group = &group;

    port.now_ms = 1000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 0.0, 0.0, 0.0, 19.0, 12, 0, periods, 1, &port),
                     0);
    port.now_ms = 1999;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 0.0, 0.0, 0.0, 19.0, 12, 0, periods, 1, &port),
                     0);
    printf("c8 soc debounce 1000 t=1999 -> P=%.6f\n", coord.target_pcs_power_kw);
    assert_float_equal(coord.target_pcs_power_kw, -100.0, EPS);

    port.now_ms = 2000;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 0.0, 0.0, 0.0, 19.0, 12, 0, periods, 1, &port),
                     0);
    printf("c8 soc debounce 1000 t=2000 -> P=%.6f\n", coord.target_pcs_power_kw);
    assert_float_equal(coord.target_pcs_power_kw, -10.0, EPS);
}

/* Review 7 / PF-fix-B rule 2: the port forwards grid.online, system.all_online
 * and system.any_pcs_online. A probe in the PF slot records the snapshot; INIT
 * defaults every online flag to true. */
static void test_c8_online_flags_forwarded(void **state) {
    (void)state;
    const iems_coordinator_cycle_port_t init = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    assert_true(init.grid_online);
    assert_true(init.all_online);
    assert_true(init.any_pcs_online);

    fake_strategy_t probe = {.rc = IEMS_STRAT_IDLE};
    iems_strategy_t probe_s = make_fake(&probe, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {.pf = &probe_s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.now_ms = 1234;
    port.group = &group;
    port.grid_online = false;
    port.all_online = false;
    port.any_pcs_online = false;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c8 online false/false/false -> seen %d/%d/%d\n", (int)probe.grid_online,
           (int)probe.all_online, (int)probe.any_pcs_online);
    assert_int_equal(probe.grid_online, 0u);
    assert_int_equal(probe.all_online, 0u);
    assert_int_equal(probe.any_pcs_online, 0u);

    port.grid_online = true;
    port.all_online = true;
    port.any_pcs_online = true;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c8 online true/true/true -> seen %d/%d/%d\n", (int)probe.grid_online,
           (int)probe.all_online, (int)probe.any_pcs_online);
    assert_int_equal(probe.grid_online, 1u);
    assert_int_equal(probe.all_online, 1u);
    assert_int_equal(probe.any_pcs_online, 1u);

    /* any split from all: one usable PCS while the rest are offline. */
    port.all_online = false;
    port.any_pcs_online = true;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 100.0, 0.0, 0.0, 0.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c8 online true/false/true -> seen %d/%d/%d\n", (int)probe.grid_online,
           (int)probe.all_online, (int)probe.any_pcs_online);
    assert_int_equal(probe.all_online, 0u);
    assert_int_equal(probe.any_pcs_online, 1u);
}

/* c7c A2: port.grid_s_kva is the one source of the EV apparent sample. A
 * probe slot captures the coordinator snapshot and sees 1100; the real EV
 * adapter, run on that exact snapshot, finds 1100 >= the 1000 threshold with a
 * latch older than the 3 s enter delay, so it overloads. Overload target from
 * the spec: cp 499 - floor(max_grid 100 - expansion 50) = 449, reason
 * ev:overload; the non-overload arms keep 499 or add, never 449. */
static void test_c7c_a2_port_s_forwarded(void **state) {
    (void)state;
    iems_strategy_config_t cfg = port_full_cfg();
    cfg.u.ev.max_load_kw = 1000.0;      /* overload threshold (apparent sample) */
    cfg.u.ev.overload_start_kw = 50.0;  /* active expansion_start */

    fake_strategy_t probe = {.rc = IEMS_STRAT_IDLE};
    iems_strategy_t probe_s = make_fake(&probe, IEMS_STRAT_PF, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t probe_group = {.pf = &probe_s};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    iems_coordinator_cycle_port_t port = IEMS_COORDINATOR_CYCLE_PORT_INIT;
    port.now_ms = 13000;
    port.grid_s_kva = 1100.0;
    port.cfg = &cfg;
    port.group = &probe_group;
    assert_int_equal(iems_coordinator_evaluate_cycle_periods_port(
                         &coord, 800.0, 0.0, 0.0, 499.0, 50.0, 12, 0, NULL, 0, &port),
                     0);
    printf("c7c A2 probe -> in.grid.s=%.6f\n", probe.seen.grid.s_kva);
    assert_float_equal(probe.seen.grid.s_kva, 1100.0, EPS);

    iems_ev_strategy_ctx_t ev;
    ev_golden_init(&ev);
    ev.phase.phase = IEMS_EV_PHASE_ACTIVE;
    ev.phase.active.prev_target_kw = 499.0;
    ev.phase.overload.latched = true; /* latch older than the 3 s enter delay */
    ev.phase.overload.since_ms = 0;
    ev.max_grid_kw = 100.0;
    const iems_strategy_t *s = iems_ev_strategy(&ev);
    iems_strategy_output_t out;
    memset(&out, 0xA5, sizeof out);
    assert_int_equal(s->ops->step(s->self, &probe.seen, &out), IEMS_STRAT_OK);
    printf("c7c A2 EV overload -> EV=%.6f reason=%s\n", out.setpoints.ev_limit_kw,
           out.reason != NULL ? out.reason : "(null)");
    assert_float_equal(out.setpoints.ev_limit_kw, 449.0, EPS);
    assert_string_equal(out.reason, "ev:overload");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_economic_tou_target),
        cmocka_unit_test(test_economic_transformer_envelope),
        cmocka_unit_test(test_economic_demand_limit),
        cmocka_unit_test(test_economic_soc_gate),
        cmocka_unit_test(test_economic_invalid_clock_is_no_period),
        cmocka_unit_test(test_economic_no_context_idle),
        cmocka_unit_test(test_economic_cfg_is_not_context),
        cmocka_unit_test(test_economic_bad_config),
        cmocka_unit_test(test_anti_rev_passthrough),
        cmocka_unit_test(test_anti_rev_charges_below_ceiling),
        cmocka_unit_test(test_anti_rev_curtails_pv_at_ceiling),
        cmocka_unit_test(test_anti_rev_decays_when_idle_then_recharges),
        cmocka_unit_test(test_anti_rev_bad_config),
        cmocka_unit_test(test_group_matrix_real_adapters),
        cmocka_unit_test(test_c1_anti_rev_at_soc_ceiling),
        cmocka_unit_test(test_c2_pid_output_floor),
        cmocka_unit_test(test_c3_deadband_equality_idle),
        cmocka_unit_test(test_c4_demand_includes_ev),
        cmocka_unit_test(test_helper_one_group_call),
        cmocka_unit_test(test_helper_economic_non_ok_has_no_p),
        cmocka_unit_test(test_helper_null_args_do_not_write_final),
        cmocka_unit_test(test_c5_apply_group_maps_bits_on_non_ok),
        cmocka_unit_test(test_c6_apply_group_calls_once),
        cmocka_unit_test(test_coordinator_invalid_clock_no_period),
        cmocka_unit_test(test_c8_a1_port_null_matches_old),
        cmocka_unit_test(test_c8_a2_single_cfg_five_slots),
        cmocka_unit_test(test_c8_a3_cfg_with_default_group),
        cmocka_unit_test(test_c8_a4_alias_group_maps_fallback),
        cmocka_unit_test(test_c8_a5_port_guards),
        cmocka_unit_test(test_c8_a6_bit_gates_value),
        cmocka_unit_test(test_c8_non_ok_p_maps_q_ev),
        cmocka_unit_test(test_c8_partial_group_keeps_p),
        cmocka_unit_test(test_c8_zero_port_is_offline),
        cmocka_unit_test(test_c8_last_group_result),
        cmocka_unit_test(test_c8_soc_debounce_forwarded),
        cmocka_unit_test(test_c8_online_flags_forwarded),
        cmocka_unit_test(test_c7c_a2_port_s_forwarded),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
