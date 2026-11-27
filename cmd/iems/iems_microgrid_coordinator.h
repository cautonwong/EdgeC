/**
 * @file iems_microgrid_coordinator.h
 * @brief Production Commercial Microgrid EMS Coordinator: Zero Export, Demand Shaving & TOU
 * Arbitrage
 */

#ifndef IEMS_MICROGRID_COORDINATOR_H
#define IEMS_MICROGRID_COORDINATOR_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_tou_demand.h"

#define IEMS_MAX_SCHEDULE_SLOTS 24

typedef struct {
    uint8_t start_hour;
    uint8_t start_minute;
    uint8_t end_hour;
    uint8_t end_minute;
    double target_power_kw;  // 计划充放电功率 (kW), 正放负充
} iems_tou_schedule_slot_t;

typedef struct {
    iems_tou_schedule_slot_t slots[IEMS_MAX_SCHEDULE_SLOTS];
    uint8_t slot_count;
    bool is_schedule_enabled;
} iems_tou_planner_t;

typedef struct {
    // 物理实时量 (kW)
    double p_grid_kw;     // 关口有功功率 (正为从电网受电, 负为向电网倒送)
    double p_pv_kw;       // 光伏实时总有功功率 (kW >= 0)
    double p_battery_kw;  // 储能实时总功率 (正放电, 负充电)
    double p_load_kw;     // 厂区负载总功率 (kW >= 0)
    double p_ev_kw;       // 充电桩负荷功率 (kW >= 0)

    // 控制约束
    double transformer_capacity_kva;  // 变压器额定容量 (kVA, 如 630kVA)
    double demand_limit_kw;           // 需量控制红线 (kW, 如 500kW)
    double anti_reverse_deadband_kw;  // 防逆流安全死区 (kW, 如 5kW)

    // PID 快速防逆流闭环参数 (<100ms)
    double pid_kp;
    double pid_ki;
    double pid_kd;
    double pid_integral;
    double pid_prev_error;

    // 需量预测与滑窗统计 (15分钟滚动负荷均值)
    double demand_window_sum;
    uint32_t demand_window_samples;
    double demand_15min_avg_kw;

    // SOC 全局边界 (放电下限, 充电上限), 用 iems_coordinator_set_soc_bounds 写入
    double soc_min_pct;
    double soc_max_pct;

    iems_td_state_t td_state;  // iems_td_evaluate 的跨拍状态

    // 输出调度指令
    double target_pcs_power_kw;     // 建议下发 PCS 功率 (正放负充, kW)
    double target_pv_limit_kw;      // 建议下发光伏出力限额 (kW)
    bool is_anti_reverse_active;    // 是否触发防逆流调节
    bool is_demand_shaving_active;  // 是否触发需量削峰
} iems_microgrid_coordinator_t;

/**
 * @brief 初始化微电网多能协同协调器
 */
void iems_coordinator_init(iems_microgrid_coordinator_t* coord, double transformer_kva,
                           double demand_limit_kw);

/**
 * @brief 配置标准 2充2放 分时电价 (TOU) 峰谷套利计划排程
 */
void iems_coordinator_setup_default_tou(iems_tou_planner_t* planner);

/**
 * @brief 毫秒级微电网功率平衡与防逆流/需量控制闭环计算 (100ms 周期执行)
 * @param p_grid 关口功率 (kW)
 * @param p_pv 光伏功率 (kW)
 * @param p_load 负荷功率 (kW)
 * @param p_ev 充电桩功率 (kW)
 * @param battery_soc 电池当前 SOC (0.0 ~ 100.0)
 * @param current_hour 当前挂钟小时 (0~23)
 * @param current_minute 当前挂钟分钟 (0~59)
 * @param planner TOU 调度计划
 */
int iems_coordinator_evaluate_cycle(iems_microgrid_coordinator_t* coord, double p_grid, double p_pv,
                                    double p_load, double p_ev, double battery_soc,
                                    uint8_t current_hour, uint8_t current_minute,
                                    const iems_tou_planner_t* planner);

/**
 * @brief 设置 SOC 全局边界 (放电下限, 充电上限)
 * @return 0 写入成功; -1 非有限或 min<0、max>100、min>=max, 字段不变
 */
int iems_coordinator_set_soc_bounds(iems_microgrid_coordinator_t* coord, double min, double max);

/**
 * @brief 与 evaluate_cycle 同逻辑, period 表由调用方给, SOC 边界用 coord 字段
 * @param periods 调用方时段表; periods == NULL 且 period_count > 0 时返回 -1
 */
int iems_coordinator_evaluate_cycle_periods(iems_microgrid_coordinator_t* coord, double p_grid,
                                            double p_pv, double p_load, double p_ev,
                                            double battery_soc, uint8_t current_hour,
                                            uint8_t current_minute,
                                            const iems_td_period_t* periods,
                                            size_t period_count);

/**
 * @brief 重置防逆流 PID 积分与历史状态
 */
void iems_coordinator_reset_pid(iems_microgrid_coordinator_t* coord);

#ifdef __cplusplus
}
#endif

#endif  // IEMS_MICROGRID_COORDINATOR_H
