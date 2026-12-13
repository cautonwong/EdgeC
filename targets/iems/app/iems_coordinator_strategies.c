/**
 * @file iems_coordinator_strategies.c
 * @brief P5-03b c4: coordinator-side strategy adapters for the group.
 */

#include "iems_coordinator_strategies.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define COORD_PID_DT_S 0.1
#define COORD_PID_INTEGRAL_LIMIT 500.0
#define COORD_MINUTE_OF_DAY_MAX 1439u

static iems_strategy_result_t economic_step(void *self, const iems_strategy_input_t *in,
                                            iems_strategy_output_t *out);
static iems_strategy_result_t anti_rev_step(void *self, const iems_strategy_input_t *in,
                                            iems_strategy_output_t *out);

static const iems_strategy_ops_t ECONOMIC_OPS = {.step = economic_step};
static const iems_strategy_ops_t ANTI_REV_OPS = {.step = anti_rev_step};

/* Module-static handles; the constructors refresh self. One coordinator runs
 * on one thread, so the pointer is used immediately and never held. */
static iems_strategy_t g_economic = {
    .ops = &ECONOMIC_OPS,
    .kind = IEMS_STRAT_TOU,
    .role = IEMS_STRAT_ROLE_DECIDE,
    .period_ms = 100u,
    .self = NULL,
};

static iems_strategy_t g_anti_rev = {
    .ops = &ANTI_REV_OPS,
    .kind = IEMS_STRAT_ANTI_REVERSE,
    .role = IEMS_STRAT_ROLE_LIMIT,
    .period_ms = 100u,
    .self = NULL,
};

static const char *td_reason(iems_td_reason_t reason) {
    switch (reason) {
        case IEMS_TD_REASON_TOU_CHARGE:
            return "td:tou-charge";
        case IEMS_TD_REASON_TOU_DISCHARGE:
            return "td:tou-discharge";
        case IEMS_TD_REASON_DEMAND_CHARGE:
            return "td:demand-charge";
        case IEMS_TD_REASON_DEMAND_DISCHARGE:
            return "td:demand-discharge";
        case IEMS_TD_REASON_SOC_LIMIT:
            return "td:soc-limit";
        case IEMS_TD_REASON_NO_PERIOD:
            return "td:no-period";
        case IEMS_TD_REASON_INVALID:
            return "td:invalid";
        case IEMS_TD_REASON_NONE:
        default:
            return "td:none";
    }
}

/* The coordinator encodes an invalid hour/minute as UINT16_MAX; the port clock
 * has no hour/minute pair. Valid values keep the old second_of_day mapping
 * (minute_of_day * 60 + 1). */
static uint32_t clock_second_of_day(const iems_strategy_clock_t *clock) {
    if (clock->minute_of_day > COORD_MINUTE_OF_DAY_MAX) return UINT32_MAX;
    return (uint32_t)clock->minute_of_day * 60u + 1u;
}

static iems_strategy_result_t economic_step(void *self, const iems_strategy_input_t *in,
                                            iems_strategy_output_t *out) {
    if (self == NULL || in == NULL || out == NULL) return IEMS_STRAT_BAD_CONFIG;
    iems_microgrid_coordinator_t *coord = self;
    memset(out, 0, sizeof *out);
    out->result = IEMS_STRAT_IDLE;
    if (in->consumer_ctx == NULL) return IEMS_STRAT_IDLE;

    const iems_coordinator_strategy_ctx_t *ctx = in->consumer_ctx;
    if (ctx->period_count > 0u && ctx->periods == NULL) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return IEMS_STRAT_BAD_CONFIG;
    }

    const iems_td_config_t td_cfg = {
        .periods = ctx->periods,
        .period_count = ctx->period_count,
        .demand = {.mode = IEMS_TD_DEMAND_LIMIT, .limit_kw = in->limits.demand_limit_kw},
        .soc_min_pct = in->limits.soc_min_pct,
        .soc_max_pct = in->limits.soc_max_pct,
        .max_charge_kw = in->limits.pcs_charge_max_kw,
        .max_discharge_kw = in->limits.pcs_discharge_max_kw,
    };
    const iems_td_input_t td_in = {
        .second_of_day = clock_second_of_day(&in->clock),
        .month = 1,
        .soc_pct = in->system.soc_pct,
        .grid_kw = in->system.load_p_kw + in->system.ev_p_kw - in->system.pv_p_kw,
        .demand_kw = coord->demand_15min_avg_kw,
        .window_elapsed_min = 0,
    };
    iems_td_decision_t decision = iems_td_evaluate(&td_cfg, &coord->td_state, &td_in);
    coord->td_state = decision.next_state;
    coord->is_demand_shaving_active =
        decision.demand_active && decision.target_power_kw > 0.0;

    out->result = IEMS_STRAT_OK;
    out->setpoints.valid_mask = IEMS_STRAT_OUT_PCS_P;
    out->setpoints.pcs_p_kw = decision.target_power_kw;
    out->setpoints.ts_ms = in->clock.ts_ms;
    out->reason = td_reason(decision.reason);
    return IEMS_STRAT_OK;
}

static iems_strategy_result_t anti_rev_step(void *self, const iems_strategy_input_t *in,
                                            iems_strategy_output_t *out) {
    if (self == NULL || in == NULL || out == NULL) return IEMS_STRAT_BAD_CONFIG;
    iems_microgrid_coordinator_t *coord = self;
    memset(out, 0, sizeof *out);
    if (in->desired == NULL || (in->desired->valid_mask & IEMS_STRAT_OUT_PCS_P) == 0u) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return IEMS_STRAT_BAD_CONFIG;
    }

    const double desired_p = in->desired->pcs_p_kw;
    const double deadband = in->limits.anti_reverse_kw;
    const double p_grid = in->grid.p_kw;

    out->result = IEMS_STRAT_OK;
    out->setpoints.valid_mask = IEMS_STRAT_OUT_PCS_P;
    out->setpoints.pcs_p_kw = desired_p;
    out->setpoints.ts_ms = in->clock.ts_ms;
    out->reason = "coordinator:economic";

    if (p_grid < deadband) {
        coord->is_anti_reverse_active = true;
        double error = deadband - p_grid;
        coord->pid_integral += error * COORD_PID_DT_S;
        if (coord->pid_integral > COORD_PID_INTEGRAL_LIMIT) {
            coord->pid_integral = COORD_PID_INTEGRAL_LIMIT;
        }
        if (coord->pid_integral < -COORD_PID_INTEGRAL_LIMIT) {
            coord->pid_integral = -COORD_PID_INTEGRAL_LIMIT;
        }

        double derivative = (error - coord->pid_prev_error) / COORD_PID_DT_S;
        double pid_out = coord->pid_kp * error + coord->pid_ki * coord->pid_integral +
                         coord->pid_kd * derivative;
        coord->pid_prev_error = error;
        if (pid_out < error) pid_out = error;

        if (in->system.soc_pct < in->limits.soc_max_pct) {
            out->setpoints.pcs_p_kw = desired_p - pid_out;
        } else {
            double surplus_kw = deadband - p_grid;
            out->setpoints.valid_mask |= IEMS_STRAT_OUT_PV_LIMIT;
            out->setpoints.pv_limit_kw =
                (in->system.pv_p_kw > surplus_kw) ? (in->system.pv_p_kw - surplus_kw) : 0.0;
        }
        out->reason = "coordinator:anti-reverse";
    } else {
        coord->is_anti_reverse_active = false;
        coord->pid_prev_error = 0.0;
        if (coord->pid_integral > 0.0) {
            coord->pid_integral *= 0.95;
        }
    }
    return IEMS_STRAT_OK;
}

iems_strategy_result_t iems_coordinator_group_step(const iems_strategy_group_t *g,
                                                   const iems_strategy_input_t *in,
                                                   iems_strategy_output_t *final) {
    if (g == NULL || in == NULL || final == NULL) return IEMS_STRAT_BAD_CONFIG;
    return iems_strategy_group_step(g, in, final);
}

iems_strategy_result_t iems_coordinator_apply_group(iems_microgrid_coordinator_t *coord,
                                                    const iems_strategy_group_t *g,
                                                    const iems_strategy_input_t *in,
                                                    double pv_kw) {
    if (coord == NULL) return IEMS_STRAT_BAD_CONFIG;
    if (g == NULL || in == NULL) {
        coord->last_group_result = IEMS_STRAT_BAD_CONFIG;
        return IEMS_STRAT_BAD_CONFIG;
    }

    iems_strategy_output_t final;
    iems_strategy_result_t result = iems_coordinator_group_step(g, in, &final);
    coord->last_group_result = result;

    if ((final.setpoints.valid_mask & IEMS_STRAT_OUT_PCS_P) != 0u) {
        coord->target_pcs_power_kw = final.setpoints.pcs_p_kw;
    }
    coord->target_pv_limit_kw =
        ((final.setpoints.valid_mask & IEMS_STRAT_OUT_PV_LIMIT) != 0u)
            ? final.setpoints.pv_limit_kw
            : pv_kw;
    coord->target_pcs_q_kvar = ((final.setpoints.valid_mask & IEMS_STRAT_OUT_PCS_Q) != 0u)
                                   ? final.setpoints.pcs_q_kvar
                                   : 0.0;
    coord->has_pcs_q = (final.setpoints.valid_mask & IEMS_STRAT_OUT_PCS_Q) != 0u;
    if ((final.setpoints.valid_mask & IEMS_STRAT_OUT_EV_LIMIT) != 0u) {
        coord->target_ev_limit_kw = final.setpoints.ev_limit_kw;
        coord->has_ev_limit = true;
    } else {
        coord->target_ev_limit_kw = 0.0;
        coord->has_ev_limit = false;
    }
    return result;
}

const iems_strategy_t *iems_coordinator_economic_strategy(iems_microgrid_coordinator_t *coord) {
    g_economic.self = coord;
    return &g_economic;
}

const iems_strategy_t *iems_coordinator_anti_rev_strategy(iems_microgrid_coordinator_t *coord) {
    g_anti_rev.self = coord;
    return &g_anti_rev;
}
