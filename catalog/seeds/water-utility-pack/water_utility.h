/* water-utility-pack seed: 水务南向接入范例 pure decision core
 * (恒压供水 / 泵组轮换 / 漏损率估算 / 水质越限报警).
 *
 * 纯 C11，无 SDK、无堆分配、无文件、无锁、无可写全局；状态全部由调用方
 * 栈/静态持有。宿主胶水 water_utility_app.c 通过 SDK 读合成点位、调本核、
 * publish 输出点位并 log 一行摘要。
 *
 * 恒定压力供水（带死区，4 台泵）：
 *   - 压力 < setpoint - deadband: 选一台停机泵启动，选累计运行时长最短者
 *     （等时长并列取编号最小者，确定性）；全部已运行则保持（饱和）。
 *   - 压力 > setpoint + deadband: 选一台运行泵停止，选累计运行时长最长者
 *     （等时长并列取编号最小者）；全部已停则保持（饱和）。
 *   - 死区内（含边界）: 全部 hold，目标运行台数 = 当前运行台数。
 *   - 清水池液位 < level_low_low_m: 防干转保护优先于恒压 —— 全部泵 STOP，
 *     目标运行台数 0，dry_run=true，置 WU_FLAG_DRY_RUN。严格“低于”触发；
 *     液位 == level_low_low_m 不触发。
 *   - 轮换即上述按运行时长选泵规则，不按固定编号轮转。
 *
 * 漏损率估算：
 *   leak_rate_pct = (supply_m3 - billed_m3) / supply_m3 * 100.0
 *   仅当 supply_m3 > 0 且 billed_m3 >= 0 且 billed_m3 <= supply_m3 时有效；
 *   否则 leak_valid=false，leak_rate_pct 固定为哨兵 WU_LEAK_INVALID_PCT
 *   (-1.0)，并置 WU_FLAG_LEAK_INVALID，绝不产出看似合理的假百分比。
 *   该式只是估算口径（供水/售水量差率），不是法定漏损认定；详见 README。
 *
 * 水质越限（仅报警，不参与泵控制）：
 *   turbidity_ntu / residual_cl_mg_l / ph 超出配置 [min, max]（含边界不算
 *   越限）时分别置 WU_ALARM_TURBIDITY / WU_ALARM_RESIDUAL_CL / WU_ALARM_PH。
 *
 * 评估顺序（fail-closed，配置/数据异常优先于一切控制）：
 *   1. 配置非法 -> 四泵 STOP、target=0、dry_run=false、漏损无效、alarms=0、
 *      flags=CONFIG_ERROR|LEAK_INVALID、reason=config_error。
 *   2. quality_good=false 或 age_s > stale_limit_s -> 四泵 STOP、target=0、
 *      flags=STALE|LEAK_INVALID、reason=stale（坏质量/掉线/陈旧降级停机）。
 *   3. 输入非有限、负流量、压力越出 [pressure_min_kpa, pressure_max_kpa]、
 *      液位/浊度/余氯为负、pH 不在 [0,14]、运行时长非有限/为负 ->
 *      四泵 STOP、target=0、flags=INPUT_INVALID|LEAK_INVALID、reason=invalid。
 *   4. 正常：先算水质报警与漏损率，再按“干转保护 > 恒压死区控制”决策。
 *      supply/billed 的域检查只影响漏损有效位，不阻断泵控制。
 */
#ifndef WATER_UTILITY_H
#define WATER_UTILITY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WU_PUMPS 4
/* 漏损率无效哨兵（合法百分比范围为 [0, 100]）；同时用 leak_valid 判定。 */
#define WU_LEAK_INVALID_PCT (-1.0)
#define WU_MAX_AGE_S 4294967295u

typedef enum {
    WU_PUMP_HOLD = 0,
    WU_PUMP_START = 1,
    WU_PUMP_STOP = 2
} wu_pump_cmd_t;

typedef enum {
    WU_REASON_DEADBAND = 0,
    WU_REASON_START_PUMP,
    WU_REASON_STOP_PUMP,
    WU_REASON_PRESSURE_LOW_SATURATED,
    WU_REASON_PRESSURE_HIGH_SATURATED,
    WU_REASON_DRY_RUN,
    WU_REASON_STALE,
    WU_REASON_INVALID,
    WU_REASON_CONFIG_ERROR
} wu_reason_t;

/* decision.alarm_mask 位定义（水质越限只报警，不参与控制）。 */
#define WU_ALARM_TURBIDITY 0x01u
#define WU_ALARM_RESIDUAL_CL 0x02u
#define WU_ALARM_PH 0x04u

/* decision.flags 位定义。 */
#define WU_FLAG_DRY_RUN 0x01u
#define WU_FLAG_STALE 0x02u
#define WU_FLAG_INPUT_INVALID 0x04u
#define WU_FLAG_CONFIG_ERROR 0x08u
#define WU_FLAG_LEAK_INVALID 0x10u

typedef struct {
    double pressure_setpoint_kpa; /* 恒压设定压力，> 0 */
    double pressure_deadband_kpa; /* 死区，>= 0 且 < setpoint */
    double pressure_min_kpa;      /* 压力输入合理下限，>= 0 */
    double pressure_max_kpa;      /* 压力输入合理上限，> min */
    double level_low_low_m;       /* 低低液位防干转限，>= 0 */
    double turbidity_min_ntu;
    double turbidity_max_ntu;     /* min < max */
    double residual_cl_min_mg_l;
    double residual_cl_max_mg_l;  /* min < max */
    double ph_min;
    double ph_max;                /* min < max，且均在 [0, 14] */
    uint32_t stale_limit_s;       /* age_s > 此值视为陈旧，> 0 */
} wu_config_t;

typedef struct {
    double flow_m3h;         /* 出厂/泵站流量，>= 0 */
    double pressure_kpa;     /* 管网压力，须在配置合理域内 */
    double level_m;          /* 清水池液位，>= 0 */
    double turbidity_ntu;    /* 浊度，>= 0 */
    double residual_cl_mg_l; /* 余氯，>= 0 */
    double ph;               /* 0..14 */
    bool pump_running[WU_PUMPS];
    double pump_runtime_h[WU_PUMPS]; /* 累计运行时长，>= 0 */
    double supply_m3;                 /* 累计供水量 */
    double billed_m3;                 /* 累计售水量 */
    uint32_t age_s;                   /* 数据年龄（秒） */
    bool quality_good;                /* 任一读失败/坏质量为 false */
} wu_input_t;

typedef struct {
    wu_pump_cmd_t pump_cmd[WU_PUMPS];
    int target_running;   /* 应用指令后的目标运行台数 0..4 */
    bool dry_run;         /* 低低液位防干转保护标志 */
    double leak_rate_pct; /* 有效 [0,100]；无效为 WU_LEAK_INVALID_PCT */
    bool leak_valid;
    uint32_t alarm_mask;  /* WU_ALARM_* 位或 */
    uint32_t flags;       /* WU_FLAG_* 位或 */
    wu_reason_t reason;
} wu_decision_t;

/* 示例默认配置（合成占位，非饮用水标准或现场整定值）。上线前按现场管网
 * 压力设定、水池低低液位、当地水质标准与传感器校准重新整定。 */
extern const wu_config_t wu_default_config;

/* 配置合法性校验：有限性、设定压力>0、死区>=0 且 <设定值、各限值
 * min<max、pH 在 [0,14]、stale_limit_s>0、压力输入域 min<max 且 min>=0。 */
bool wu_config_valid(const wu_config_t *cfg);

const char *wu_reason_name(wu_reason_t reason);
const char *wu_pump_cmd_name(wu_pump_cmd_t cmd);

/* 单步纯求值：同 (cfg, input) 恒得同一 decision。cfg 为 NULL 或非法返回
 * reason=config_error；input 为 NULL 返回 reason=invalid（均 fail-closed）。 */
wu_decision_t wu_evaluate(const wu_config_t *cfg, const wu_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* WATER_UTILITY_H */
