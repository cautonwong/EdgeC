/**
 * @file iems_microgrid_coordinator.c
 * @brief Production Commercial Microgrid EMS Coordinator Implementation
 */

#include "iems_microgrid_coordinator.h"
#include "iems_tou_demand.h"

#include <math.h>
#include <string.h>

void iems_coordinator_init(iems_microgrid_coordinator_t* coord, double transformer_kva,
                           double demand_limit_kw) {
    if (!coord) return;
    memset(coord, 0, sizeof(iems_microgrid_coordinator_t));
    coord->transformer_capacity_kva = (transformer_kva > 0.0) ? transformer_kva : 630.0;
    coord->demand_limit_kw = (demand_limit_kw > 0.0) ? demand_limit_kw : 500.0;
    coord->anti_reverse_deadband_kw = 5.0;  // 5kW 安全防倒送裕度
    coord->soc_min_pct = 10.0;
    coord->soc_max_pct = 95.0;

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
    coord->soc_min_pct = min;
    coord->soc_max_pct = max;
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
static size_t planner_to_periods(const iems_tou_planner_t* planner, iems_td_period_t* periods) {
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
                                              .soc_min_pct = 0.0,
                                              .soc_max_pct = 100.0,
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
        period_count = planner_to_periods(planner, periods);
    }
    return iems_coordinator_evaluate_cycle_periods(coord, p_grid, p_pv, p_load, p_ev, battery_soc,
                                                   current_hour, current_minute, periods,
                                                   period_count);
}

int iems_coordinator_evaluate_cycle_periods(iems_microgrid_coordinator_t* coord, double p_grid,
                                            double p_pv, double p_load, double p_ev,
                                            double battery_soc, uint8_t current_hour,
                                            uint8_t current_minute,
                                            const iems_td_period_t* periods,
                                            size_t period_count) {
    if (!coord) return -1;
    if (!periods && period_count > 0u) return -1;

    coord->p_grid_kw = p_grid;
    coord->p_pv_kw = p_pv;
    coord->p_load_kw = p_load;
    coord->p_ev_kw = p_ev;

    double total_consumption = p_load + p_ev;
    double net_load = total_consumption - p_pv;

    // 滑动窗口需量更新 (与 iems_tou_demand 共用同一份纯算法)
    iems_td_window_add(&coord->demand_window_sum, &coord->demand_window_samples, net_load,
                       9000u);
    coord->demand_15min_avg_kw =
        iems_td_window_average(coord->demand_window_sum, coord->demand_window_samples);

    // 1. TOU + 需量的唯一决策源: 每拍一次 iems_td_evaluate
    const iems_td_config_t td_cfg = {
        .periods = periods,
        .period_count = period_count,
        .demand = {.mode = IEMS_TD_DEMAND_LIMIT, .limit_kw = coord->demand_limit_kw},
        // 模块在 target <= floor 时禁放、>= ceiling 时禁充；per-slot 边界在模块内收窄
        .soc_min_pct = coord->soc_min_pct,
        .soc_max_pct = coord->soc_max_pct,
        // 变压器容量即充放电包络 (kVA ~= kW)
        .max_charge_kw = coord->transformer_capacity_kva,
        .max_discharge_kw = coord->transformer_capacity_kva};
    const iems_td_input_t td_in = {
        .second_of_day = iems_td_second_of_day(current_hour, current_minute),
        .month = 1,
        .soc_pct = battery_soc,
        .grid_kw = net_load,
        .demand_kw = coord->demand_15min_avg_kw,
        .window_elapsed_min = 0};
    iems_td_decision_t decision = iems_td_evaluate(&td_cfg, &coord->td_state, &td_in);
    coord->td_state = decision.next_state;

    coord->target_pcs_power_kw = decision.target_power_kw;
    coord->target_pv_limit_kw = p_pv;  // Default full generation
    coord->is_anti_reverse_active = false;
    coord->is_demand_shaving_active = decision.demand_active && decision.target_power_kw > 0.0;

    // 3. 动态防逆流闭环 (Anti-Reverse Power Flow / Zero Export with Fast PID):
    // 关口功率倒送 (p_grid < safety_deadband, 出现向电网反送电风险)
    if (p_grid < coord->anti_reverse_deadband_kw) {
        coord->is_anti_reverse_active = true;
        double error = coord->anti_reverse_deadband_kw - p_grid;

        // PID 调节量计算 (dt = 0.1s = 100ms)
        double dt = 0.1;
        coord->pid_integral += error * dt;
        if (coord->pid_integral > 500.0) coord->pid_integral = 500.0;
        if (coord->pid_integral < -500.0) coord->pid_integral = -500.0;

        double derivative = (error - coord->pid_prev_error) / dt;
        double pid_out = coord->pid_kp * error + coord->pid_ki * coord->pid_integral +
                         coord->pid_kd * derivative;
        coord->pid_prev_error = error;

        if (pid_out < error) pid_out = error;

        // 优先利用储能加大充电功率吸收余电；充电上限用配置的 SOC 边界
        if (battery_soc < coord->soc_max_pct) {
            coord->target_pcs_power_kw -= pid_out;  // 进一步加大充电功率 (负值加大)
        } else {
            // 储能已满，光伏逆变器快速降额限出力
            double surplus_kw = coord->anti_reverse_deadband_kw - p_grid;
            coord->target_pv_limit_kw = (p_pv > surplus_kw) ? (p_pv - surplus_kw) : 0.0;
        }
    } else {
        // 无倒送风险时缓慢复位 PID 误差
        coord->pid_prev_error = 0.0;
        if (coord->pid_integral > 0.0) {
            coord->pid_integral *= 0.95;
        }
    }

    return 0;
}
