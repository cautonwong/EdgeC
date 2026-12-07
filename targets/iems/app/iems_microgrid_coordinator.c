/**
 * @file iems_microgrid_coordinator.c
 * @brief Production Commercial Microgrid EMS Coordinator Implementation
 */

#include "iems_microgrid_coordinator.h"

#include <math.h>
#include <string.h>

#include "iems_coordinator_strategies.h"
#include "iems_tou_demand.h"

void iems_coordinator_init(iems_microgrid_coordinator_t* coord, double transformer_kva,
                           double demand_limit_kw) {
    if (!coord) return;
    memset(coord, 0, sizeof(iems_microgrid_coordinator_t));
    coord->last_group_result = IEMS_STRAT_IDLE;
    coord->transformer_capacity_kva = (transformer_kva > 0.0) ? transformer_kva : 630.0;
    coord->demand_limit_kw = (demand_limit_kw > 0.0) ? demand_limit_kw : 500.0;
    coord->anti_reverse_deadband_kw = 5.0;  // 5kW 安全防倒送裕度
    coord->pcs_charge_max_kw = coord->transformer_capacity_kva;
    coord->pcs_discharge_max_kw = coord->transformer_capacity_kva;
    coord->soc_policy = (iems_soc_policy_t){0};
    iems_soc_policy_default(&coord->soc_policy);

    // 默认 PID 参数 (针对 100ms 快速闭环)
    coord->pid_kp = 1.0;
    coord->pid_ki = 0.2;
    coord->pid_kd = 0.05;
}

void iems_coordinator_reset_pid(iems_microgrid_coordinator_t* coord) {
    if (!coord) return;
    coord->pid_integral = 0.0;
    coord->pid_prev_error = 0.0;
}

int iems_coordinator_set_soc_bounds(iems_microgrid_coordinator_t* coord, double min, double max) {
    if (!coord) return -1;
    if (!isfinite(min) || !isfinite(max)) return -1;
    if (min < 0.0 || max > 100.0 || min >= max) return -1;
    iems_soc_policy_t next = coord->soc_policy;
    /* v3 configs may carry 0/100 (jsonct default). An out-of-hard-band edge is
     * clamped to the policy soft default instead of aborting boot; an in-band
     * edge (including one that touches a hard limit) is kept. Deliberate and
     * recorded in V3-DIVERGENCES.md. */
    iems_soc_policy_t defaults;
    iems_soc_policy_default(&defaults);
    next.soft_min_pct = min < next.hard_min_pct ? defaults.soft_min_pct : min;
    next.soft_max_pct = max > next.hard_max_pct ? defaults.soft_max_pct : max;
    if (next.soft_min_pct >= next.soft_max_pct) return -1;
    /* The keep target must stay inside the site band; narrow it with the band. */
    if (next.keep_target_pct < next.soft_min_pct) next.keep_target_pct = next.soft_min_pct;
    if (next.keep_target_pct > next.soft_max_pct) next.keep_target_pct = next.soft_max_pct;
    /* A site band that leaves the policy's hard limits is refused whole. */
    if (!iems_soc_policy_valid(&next)) return -1;
    coord->soc_policy = next;
    return 0;
}

int iems_coordinator_get_soc_bounds(const iems_microgrid_coordinator_t* coord, double* min,
                                    double* max) {
    if (!coord || !min || !max) return -1;
    *min = coord->soc_policy.soft_min_pct;
    *max = coord->soc_policy.soft_max_pct;
    return 0;
}

int iems_coordinator_set_soc_policy(iems_microgrid_coordinator_t* coord,
                                    const iems_soc_policy_t* policy) {
    if (!coord || !policy || !iems_soc_policy_valid(policy)) return -1;
    coord->soc_policy = *policy;
    return 0;
}

int iems_coordinator_get_soc_policy(const iems_microgrid_coordinator_t* coord,
                                    iems_soc_policy_t* out) {
    if (!coord || !out) return -1;
    *out = coord->soc_policy;
    return 0;
}

int iems_coordinator_set_power_envelope(iems_microgrid_coordinator_t* coord,
                                        const iems_power_envelope_t* in) {
    if (!coord || !in) return -1;
    if (!isfinite(in->transformer_kva) || !isfinite(in->demand_limit_kw) ||
        !isfinite(in->anti_reverse_kw) || !isfinite(in->pcs_charge_max_kw) ||
        !isfinite(in->pcs_discharge_max_kw)) {
        return -1;
    }
    if (in->transformer_kva <= 0.0 || in->demand_limit_kw < 0.0 || in->anti_reverse_kw < 0.0 ||
        in->pcs_charge_max_kw < 0.0 || in->pcs_discharge_max_kw < 0.0) {
        return -1;
    }
    coord->transformer_capacity_kva = in->transformer_kva;
    coord->demand_limit_kw = in->demand_limit_kw;
    coord->anti_reverse_deadband_kw = in->anti_reverse_kw;
    coord->pcs_charge_max_kw = in->pcs_charge_max_kw;
    coord->pcs_discharge_max_kw = in->pcs_discharge_max_kw;
    return 0;
}

int iems_coordinator_get_power_envelope(const iems_microgrid_coordinator_t* coord,
                                        iems_power_envelope_t* out) {
    if (!coord || !out) return -1;
    *out = (iems_power_envelope_t){.transformer_kva = coord->transformer_capacity_kva,
                                   .demand_limit_kw = coord->demand_limit_kw,
                                   .anti_reverse_kw = coord->anti_reverse_deadband_kw,
                                   .pcs_charge_max_kw = coord->pcs_charge_max_kw,
                                   .pcs_discharge_max_kw = coord->pcs_discharge_max_kw};
    return 0;
}

void iems_coordinator_setup_default_tou(iems_tou_planner_t* planner) {
    if (!planner) return;
    memset(planner, 0, sizeof(iems_tou_planner_t));
    planner->is_schedule_enabled = true;
    planner->slot_count = 4;

    // Slot 1: 00:00 - 08:00 (Valley 谷段充电)
    planner->slots[0] = (iems_tou_schedule_slot_t){.start_hour = 0,
                                                   .start_minute = 0,
                                                   .end_hour = 8,
                                                   .end_minute = 0,
                                                   .target_power_kw = -100.0};
    // Slot 2: 08:00 - 11:30 (Peak 峰段放电 1)
    planner->slots[1] = (iems_tou_schedule_slot_t){.start_hour = 8,
                                                   .start_minute = 0,
                                                   .end_hour = 11,
                                                   .end_minute = 30,
                                                   .target_power_kw = 100.0};
    // Slot 3: 11:30 - 14:00 (Flat 平段充电 2 / 吸收午间光伏)
    planner->slots[2] = (iems_tou_schedule_slot_t){.start_hour = 11,
                                                   .start_minute = 30,
                                                   .end_hour = 14,
                                                   .end_minute = 0,
                                                   .target_power_kw = -80.0};
    // Slot 4: 17:00 - 21:00 (Peak 尖段放电 2)
    planner->slots[3] = (iems_tou_schedule_slot_t){.start_hour = 17,
                                                   .start_minute = 0,
                                                   .end_hour = 21,
                                                   .end_minute = 0,
                                                   .target_power_kw = 120.0};
}

/* Planner slots are minute [start, end) and the sign carries the direction.
 * A non-zero start == end period would mean the whole day to the module,
 * while it never matched in minute terms, so zero-length slots are dropped. */
static size_t planner_to_periods(const iems_microgrid_coordinator_t* coord,
                                 const iems_tou_planner_t* planner, iems_td_period_t* periods) {
    size_t count = 0;
    size_t slots = planner->slot_count;
    if (slots > IEMS_MAX_SCHEDULE_SLOTS) slots = IEMS_MAX_SCHEDULE_SLOTS;

    for (size_t i = 0; i < slots; i++) {
        const iems_tou_schedule_slot_t* slot = &planner->slots[i];
        uint32_t start_sec =
            (uint32_t)slot->start_hour * 3600u + (uint32_t)slot->start_minute * 60u;
        uint32_t end_sec = (uint32_t)slot->end_hour * 3600u + (uint32_t)slot->end_minute * 60u;
        if (start_sec == end_sec) continue;
        periods[count++] = (iems_td_period_t){.start_sec = start_sec,
                                              .end_sec = end_sec,
                                              .target_power_kw = slot->target_power_kw,
                                              .soc_min_pct = coord->soc_policy.soft_min_pct,
                                              .soc_max_pct = coord->soc_policy.soft_max_pct,
                                              .price_class = IEMS_TD_PRICE_NONE};
    }
    return count;
}

int iems_coordinator_evaluate_cycle(iems_microgrid_coordinator_t* coord, double p_grid, double p_pv,
                                    double p_load, double p_ev, double battery_soc,
                                    uint8_t current_hour, uint8_t current_minute,
                                    const iems_tou_planner_t* planner) {
    if (!coord) return -1;

    iems_td_period_t periods[IEMS_MAX_SCHEDULE_SLOTS];
    size_t period_count = 0;
    if (planner && planner->is_schedule_enabled) {
        period_count = planner_to_periods(coord, planner, periods);
    }
    return iems_coordinator_evaluate_cycle_periods(coord, p_grid, p_pv, p_load, p_ev, battery_soc,
                                                   current_hour, current_minute, periods,
                                                   period_count);
}

int iems_coordinator_evaluate_cycle_periods(iems_microgrid_coordinator_t* coord, double p_grid,
                                            double p_pv, double p_load, double p_ev,
                                            double battery_soc, uint8_t current_hour,
                                            uint8_t current_minute, const iems_td_period_t* periods,
                                            size_t period_count) {
    return iems_coordinator_evaluate_cycle_periods_port(coord, p_grid, p_pv, p_load, p_ev,
                                                        battery_soc, current_hour, current_minute,
                                                        periods, period_count, NULL);
}

int iems_coordinator_evaluate_cycle_periods_port(iems_microgrid_coordinator_t* coord, double p_grid,
                                                 double p_pv, double p_load, double p_ev,
                                                 double battery_soc, uint8_t current_hour,
                                                 uint8_t current_minute,
                                                 const iems_td_period_t* periods,
                                                 size_t period_count,
                                                 const iems_coordinator_cycle_port_t* port) {
    if (!coord) return -1;
    if (!periods && period_count > 0u) return -1;
    /* cfg without a monotonic clock would silently stamp every strategy tick
     * at ts 0; reject before the snapshot writes anything. */
    if (port && port->cfg && port->now_ms == 0u) return -1;

    coord->p_grid_kw = p_grid;
    coord->p_pv_kw = p_pv;
    coord->p_load_kw = p_load;
    coord->p_ev_kw = p_ev;

    double total_consumption = p_load + p_ev;
    double net_load = total_consumption - p_pv;

    // 滑动窗口需量更新 (与 iems_tou_demand 共用同一份纯算法)
    iems_td_window_add(&coord->demand_window_sum, &coord->demand_window_samples, net_load, 9000u);
    coord->demand_15min_avg_kw =
        iems_td_window_average(coord->demand_window_sum, coord->demand_window_samples);

    // 输入快照: 每拍一次, 单位/符号沿用 iems_strategy_port.h (正放负充)。
    iems_coordinator_strategy_ctx_t ctx = {0};
    ctx.periods = periods;
    ctx.period_count = period_count;

    iems_strategy_input_t in = {0};
    in.clock.ts_ms = port ? port->now_ms : 0u;
    in.clock.minute_of_day = (current_hour <= 23u && current_minute <= 59u)
                                 ? (uint16_t)((uint16_t)current_hour * 60u + current_minute)
                                 : UINT16_MAX;
    in.grid.p_kw = p_grid;
    in.grid.q_kvar = port ? port->grid_q_kvar : 0.0;
    in.grid.s_kva = port ? port->grid_s_kva : 0.0;
    in.grid.pf = port ? port->grid_pf : 0.0;
    in.grid.online = (uint8_t)((port && !port->grid_online) ? 0u : 1u);
    in.system.pcs_p_kw = coord->target_pcs_power_kw;
    in.system.pv_p_kw = p_pv;
    in.system.load_p_kw = p_load;
    in.system.ev_p_kw = p_ev;
    in.system.soc_pct = battery_soc;
    in.system.all_online = (uint8_t)((port && !port->all_online) ? 0u : 1u);
    /* The old entry has no any-PCS signal and keeps 0; the default two slots
     * do not read it. */
    in.system.any_pcs_online = (uint8_t)(port && port->any_pcs_online);
    in.limits.transformer_kva = coord->transformer_capacity_kva;
    in.limits.demand_limit_kw = coord->demand_limit_kw;
    in.limits.anti_reverse_kw = coord->anti_reverse_deadband_kw;
    in.limits.pv_max_kw = p_pv;
    in.limits.pcs_charge_max_kw = coord->pcs_charge_max_kw;
    in.limits.pcs_discharge_max_kw = coord->pcs_discharge_max_kw;
    in.limits.soc_min_pct = coord->soc_policy.soft_min_pct;
    in.limits.soc_max_pct = coord->soc_policy.soft_max_pct;
    in.cfg = port ? port->cfg : NULL;
    in.consumer_ctx = &ctx;
    in.auto_mode = true;

    // 默认组只装经济+防逆流; 调用方给了 group 就整组采用, 槽位指针归调用方。
    iems_strategy_group_t defaults = {
        .soc_keep = NULL,
        .economic = iems_coordinator_economic_strategy(coord),
        .anti_rev = iems_coordinator_anti_rev_strategy(coord),
        .pf = NULL,
    };
    const iems_strategy_group_t* group = (port && port->group) ? port->group : &defaults;
    (void)iems_coordinator_apply_group(coord, group, &in, p_pv);

    return 0;
}
