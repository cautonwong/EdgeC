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

#define SEC(h, m) ((uint32_t)(h) * 3600u + (uint32_t)(m) * 60u)
#define EPS 1e-9
#define P_BIT ((uint32_t)IEMS_STRAT_OUT_PCS_P)
#define Q_BIT ((uint32_t)IEMS_STRAT_OUT_PCS_Q)
#define PV_BIT ((uint32_t)IEMS_STRAT_OUT_PV_LIMIT)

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
} fake_strategy_t;

static iems_strategy_result_t fake_step(void *self, const iems_strategy_input_t *in,
                                        iems_strategy_output_t *out) {
    fake_strategy_t *fake = self;
    fake->calls++;
    fake->desired = in ? in->desired : NULL;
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

/* C5 adoption guard: a non-OK group must not touch the previous outputs even
 * when the fake strategy writes garbage P=999/PV=777. The c3 group zeroes a
 * non-OK economic output, so the PV output is the observable that catches an
 * unconditional adoption. */
static void test_c5_apply_group_keeps_previous_on_non_ok(void **state) {
    (void)state;
    fake_strategy_t eco = {
        .rc = IEMS_STRAT_BAD_CONFIG,
        .write_out_always = true,
        .reply = {.result = IEMS_STRAT_OK,
                  .setpoints = {.valid_mask = P_BIT | PV_BIT,
                                .pcs_p_kw = 999.0,
                                .pv_limit_kw = 777.0}}};
    iems_strategy_t econ_t = make_fake(&eco, IEMS_STRAT_TOU, IEMS_STRAT_ROLE_DECIDE);
    iems_strategy_group_t group = {
        .soc_keep = NULL, .economic = &econ_t, .anti_rev = NULL, .pf = NULL};

    iems_microgrid_coordinator_t coord;
    iems_coordinator_init(&coord, 630.0, 500.0);
    coord.target_pcs_power_kw = 5.0;
    coord.target_pv_limit_kw = 6.0;
    fixture_t f;
    fixture_init(&f, NULL, 0);

    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 7.0),
                     IEMS_STRAT_BAD_CONFIG);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 6.0, EPS);

    eco.rc = IEMS_STRAT_IDLE;
    assert_int_equal(iems_coordinator_apply_group(&coord, &group, &f.in, 7.0), IEMS_STRAT_IDLE);
    assert_float_equal(coord.target_pcs_power_kw, 5.0, EPS);
    assert_float_equal(coord.target_pv_limit_kw, 6.0, EPS);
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
        cmocka_unit_test(test_c5_apply_group_keeps_previous_on_non_ok),
        cmocka_unit_test(test_c6_apply_group_calls_once),
        cmocka_unit_test(test_coordinator_invalid_clock_no_period),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
