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

#include "iems_soc_policy.h"
#include "iems_strategy_group.h"
#include "iems_tou_demand.h"

#define IEMS_MAX_SCHEDULE_SLOTS 24

/* The one site power envelope. The coordinator owns it; the PCS controller
 * mirrors the two PCS directions with its hardware rating as an explicit,
 * counted cap. All values are finite and >= 0, transformer > 0. */
typedef struct {
    double transformer_kva;
    double demand_limit_kw;
    double anti_reverse_kw;
    double pcs_charge_max_kw;
    double pcs_discharge_max_kw;
} iems_power_envelope_t;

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
    // PCS 充放上限 (正数幅值, kW)
    double pcs_charge_max_kw;
    double pcs_discharge_max_kw;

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

    // W2-03: the one authoritative SOC policy (hard/soft band + keep target).
    iems_soc_policy_t soc_policy;

    iems_td_state_t td_state;  // iems_td_evaluate 的跨拍状态

    // 输出调度指令
    double target_pcs_power_kw;  // 建议下发 PCS 功率 (正放负充, kW)
    double target_pcs_q_kvar;    // 建议下发 PCS 无功 (kvar), 仅 Q 位存在时写入
    bool has_pcs_q;              // 本拍 group 给出了 Q 位; false 时 target_pcs_q_kvar 不是决策
    double target_pv_limit_kw;   // 建议下发光伏出力限额 (kW)
    double target_ev_limit_kw;   // 建议下发 EV 容量限额 (kW), 仅 EV 位存在时有效
    bool has_ev_limit;           // target_ev_limit_kw 是否为本拍 EV 位给出的值
    iems_strategy_result_t last_group_result;  // 最近一次 group_step 的返回码
    bool is_anti_reverse_active;               // 是否触发防逆流调节
    bool is_demand_shaving_active;             // 是否触发需量削峰
} iems_microgrid_coordinator_t;

/**
 * @brief evaluate 的调用方端口: 旧快照缺的配置/时钟/电网采样与已组装的 group
 *
 * 每拍快照除 cfg/now_ms/grid q/s/pf/online/all_online/any_pcs_online/group
 * 外与旧入口相同.
 * group == NULL 时使用协调器自建的经济+防逆流两槽组; 非 NULL 时整体替换默认组,
 * 槽位指针归调用方所有 (economic/anti_rev 用 iems_coordinator_*_strategy(coord)
 * 构造). 缺 economic/anti_rev 就没有 P 控制, target_pcs_power_kw 保持上一拍;
 * PF/EV 通道仍按位独立合并. 协调器只采用输出, 不修改 group 或 port.
 * cfg != NULL 时 now_ms 必须 > 0; 违反返回 -1 且不写 coord、不调 group.
 *
 * 零值端口不是"未提供": grid_online/all_online 为 false 表示离线, PF 会进
 * FAULT; any_pcs_online 为 false 表示没有可用 PCS, 同样进 FAULT. 先
 * IEMS_COORDINATOR_CYCLE_PORT_INIT 起步, 再填 cfg/now/grid/group.
 * all_online 表示全部在线, any_pcs_online 表示至少一台可用; PF 恢复只看后者.
 *
 * 槽位适配器是进程级单例; 一个进程只跑一个 coordinator 及一组 PF/EV ctx,
 * 双实例会串线.
 * 固定字段: clock.utc_s/weekday 恒 0, plan 恒 NULL, auto_mode 恒 true; 当前
 * 无消费者, 调用方自写策略不得依赖.
 * port == NULL 时 grid q/s/pf 回退 0、online/all_online 回退 1、ts 回退 0、
 * cfg 回退 NULL, system.any_pcs_online 保持 0; 默认两槽不读这些字段, 所以该
 * 回退不可经默认组观测.
 */
typedef struct {
    double grid_q_kvar;
    double grid_pf;
    /* 电网表视在功率 (kVA): 与 q/pf 同一电网表采样, EV 过载判断的唯一来源 */
    double grid_s_kva;
    bool grid_online;    /* 0/1; 零值 false 是离线, 不是"未提供" */
    bool all_online;     /* 0/1; 全部在线; 零值 false 是离线, 不是"未提供" */
    bool any_pcs_online; /* 0/1; 至少一台 PCS 可用 (PF FAULT 恢复只看它) */
    uint64_t now_ms;     /* cfg != NULL 时必须 > 0 */
    const iems_strategy_config_t* cfg;  /* NULL -> in.cfg = NULL */
    const iems_strategy_group_t* group; /* NULL -> 协调器两槽 */
} iems_coordinator_cycle_port_t;

/* 零值端口表示离线; 起步用它再填 cfg/now/grid/group. */
#define IEMS_COORDINATOR_CYCLE_PORT_INIT \
    { .grid_online = true, .all_online = true, .any_pcs_online = true }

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
 * @note 本函数与 iems_coordinator_evaluate_cycle_periods 没有 grid.s_kva 来源,
 *       grid.s_kva 恒 0. EV 过载判断读 grid.s_kva ("iems_ev_strategy.c:47"),
 *       所以含 EV 槽的 group 必须改用 iems_coordinator_evaluate_cycle_periods_port
 *       并在 iems_coordinator_cycle_port_t.grid_s_kva 填同一电网表采样; 否则 EV
 *       槽看到的是 0 kVA. 默认两槽 (economic + anti_rev) 不含 EV 槽, 不受影响.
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
 * @brief 读取当前 SOC 全局边界 (放电下限, 充电上限)
 * @return 0 写 min 与 max; -1 当 coord/min/max 为 NULL, 不写任何输出
 */
int iems_coordinator_get_soc_bounds(const iems_microgrid_coordinator_t* coord, double* min,
                                    double* max);

/**
 * @brief 写入整份 SOC 策略 (W2-03 唯一事实源)
 * @return 0 写入; -1 当 coord/policy 为 NULL 或 iems_soc_policy_valid 拒绝, 字段不变
 */
int iems_coordinator_set_soc_policy(iems_microgrid_coordinator_t* coord,
                                    const iems_soc_policy_t* policy);

/**
 * @brief 读取整份 SOC 策略
 * @return 0 写入; -1 当 coord/out 为 NULL, 不写输出
 */
int iems_coordinator_get_soc_policy(const iems_microgrid_coordinator_t* coord,
                                    iems_soc_policy_t* out);

/**
 * @brief 写入站点功率包络 (唯一校验点)
 * @return 0 写入五个字段; -1 当 coord/in 为 NULL、transformer <= 0、任一值非有限或
 *         为负, 五个字段都不变
 */
int iems_coordinator_set_power_envelope(iems_microgrid_coordinator_t* coord,
                                        const iems_power_envelope_t* in);

/**
 * @brief 读取站点功率包络
 * @return 0 写五个字段; -1 当 coord/out 为 NULL, 不写任何输出
 */
int iems_coordinator_get_power_envelope(const iems_microgrid_coordinator_t* coord,
                                        iems_power_envelope_t* out);

/**
 * @brief 与 evaluate_cycle 同逻辑, period 表由调用方给, SOC 边界用 coord 字段
 * @param periods 调用方时段表; periods == NULL 且 period_count > 0 时返回 -1
 * @note 等价于 iems_coordinator_evaluate_cycle_periods_port(..., NULL), 行为不变
 */
int iems_coordinator_evaluate_cycle_periods(iems_microgrid_coordinator_t* coord, double p_grid,
                                            double p_pv, double p_load, double p_ev,
                                            double battery_soc, uint8_t current_hour,
                                            uint8_t current_minute, const iems_td_period_t* periods,
                                            size_t period_count);

/**
 * @brief 带调用方端口的周期评估: 同一快照 + cfg/单调时钟/grid q/pf/online/
 * any_pcs_online/group
 *
 * port == NULL 时与 iems_coordinator_evaluate_cycle_periods 完全同行为.
 * port != NULL 时: clock.ts_ms = now_ms, grid.q_kvar/s_kva/pf/online,
 * system.all_online/any_pcs_online 与 in.cfg 取自端口; consumer_ctx 恒为协调器自建的 period
 * 表上下文. port->cfg != NULL && port->now_ms == 0 返回 -1, 不写 coord、不调 group. 每拍至多一次
 * group_step; apply_group 按位采用 P/PV/Q/EV, 旧入口忽略其返回值.
 */
int iems_coordinator_evaluate_cycle_periods_port(iems_microgrid_coordinator_t* coord, double p_grid,
                                                 double p_pv, double p_load, double p_ev,
                                                 double battery_soc, uint8_t current_hour,
                                                 uint8_t current_minute,
                                                 const iems_td_period_t* periods,
                                                 size_t period_count,
                                                 const iems_coordinator_cycle_port_t* port);

/**
 * @brief 重置防逆流 PID 积分与历史状态
 */
void iems_coordinator_reset_pid(iems_microgrid_coordinator_t* coord);

#ifdef __cplusplus
}
#endif

#endif  // IEMS_MICROGRID_COORDINATOR_H
