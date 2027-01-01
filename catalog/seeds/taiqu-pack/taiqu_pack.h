/**
 * @file taiqu_pack.h
 * @brief 配电台区单窗口实时整合核：线损率 / 三相不平衡度 / 光伏群调 /
 *        有序充电分配。
 *
 * 分工：taiqu-algo（examples/extension_apps/taiqu-algo）负责时序窗口统计、
 * 技术线损残差与异常用电分析；本包只做单窗口实时整合面：由当前窗口的
 * 供/售电量、三相电流、光伏并网点电压与额定功率、充电需求，求出台区
 * 线损率、三相不平衡度、逐台逆变器 Volt-Watt / 功率因数指令与充电桩
 * 功率分配。不重复造时序统计。
 *
 * 精度口径（定点整数，无浮点）：
 *   - 电量 Wh（int64 累计）、电流 mA、功率 W、电压 dV（0.1 V）；
 *   - 比率 permille（‰，1000 = 100%）；
 *   - 比率与不平衡度除法四舍五入，half away from zero（正负同口径）；
 *   - 光伏限发比例、充电容量上限、公平分配基础份额按向下取整
 *     （保守限发 / 不超容量）；
 *   - 不平衡度 epsilon = max|I_phase - Iavg| / Iavg
 *     （数学等价于 max|3*I_phase - sum| / sum），与 taiqu-algo /
 *     dcu_calc_three_phase_unbalance 同口径
 *     （120/100/80 A -> 200 permille = 20.0%）。
 *   - 功率因数指令 permille：负数 = 吸收无功（感性 / 欠励磁方向），
 *     1000 = 单位功率因数；默认曲线高电压给负值以吸收无功抑制过电压。
 *
 * 算法口径：
 *   1) 线损：
 *      coverage = round(meters_valid * 1000 / meter_count)，
 *        meter_count == 0 时 coverage = 0。
 *      meter.valid == 0 为缺失（不计 valid 也不计 bad）；
 *      valid 但 wh < 0 或 wh > TAIQU_PACK_MAX_METER_WH 为坏表：
 *        meters_bad++，不计入 meters_valid 与电量和。
 *      supply_wh <= 0 或 coverage < min_coverage_permille 或
 *        meters_valid == 0：
 *          loss_valid = 0、flags |= LOSS_INSUFFICIENT、loss_rate = 0。
 *      否则：
 *          loss_rate = round((supply - sum_valid_wh) * 1000 / supply)；
 *          负值时 flags |= NEGATIVE_LOSS，loss_valid 仍为 1。
 *   2) 三相不平衡：
 *      任一电流 < 0 或 > TAIQU_PACK_MAX_CURRENT_MA：
 *        unbalance_valid = 0、flags |= UNBALANCE_INVALID、值 0、heavy = -1。
 *      Iavg == 0（三相全 0）：valid = 1、值 0、heavy = -1。
 *      否则 unbalance_permille = round(max|3*I_phase - sum| * 1000 / sum)，
 *        heavy_phase 为电流最大相（0=A/1=B/2=C，并列取低序号）。
 *   3) 光伏群调（逐台，坏台不影响其余台）：
 *      valid == 0 或 rated_w <= 0 或 rated_w > TAIQU_PACK_MAX_DEVICE_W 或
 *      voltage_dv 不在 [1000, 3000]：
 *        cmd_valid = 0、p_limit = 0、pf = 0、pv_cmds_invalid++、
 *        flags |= PV_CMD_INVALID。
 *      否则 cmd_valid = 1：
 *        电压 V = voltage_dv，V1 = v_watt_start_dv，V2 = v_watt_stop_dv；
 *        Volt-Watt 限发（向下取整，保守限发）：
 *          V <= V1        => p_limit = rated_w
 *          V >= V2        => p_limit = 0
 *          V1 < V < V2    => p_limit = rated_w * (V2 - V) / (V2 - V1)
 *        功率因数指令（负号 = 吸收无功）：
 *          V <= v_pf1_dv           => 1000
 *          v_pf1_dv < V <= v_pf2_dv => pf1_permille
 *          V > v_pf2_dv            => pf2_permille
 *      pv_limit_total_w = 有效指令 p_limit 之和。
 *   4) 有序充电：
 *      cap   = transformer_rated_w * (1000 - reserve_permille) / 1000
 *              （向下取整）
 *      avail = cap - base_load_w；base_load_w < 0 属坏数据，evaluate 返回
 *              ERR_RANGE 且 output 清零。
 *      avail < 0 => avail = 0、flags |= CHARGE_OVERLOAD（非错误码）。
 *      坏桩：online 且 (demand_w < 0 或 demand_w > TAIQU_PACK_MAX_DEVICE_W)
 *        => alloc = 0、chargers_bad++、flags |= CHARGE_BAD。
 *      offline => alloc = 0（不算坏）。
 *      PRIORITY（TAIQU_PACK_POLICY_PRIORITY）：
 *        按 priority 降序、并列 index 升序依次
 *        alloc = min(demand, 剩余)。
 *      FAIR（TAIQU_PACK_POLICY_FAIR）：
 *        avail >= 有效总需求时各得 demand；
 *        否则 alloc_i = demand_i * avail / 总需求（向下取整），
 *        余数逐瓦按 index 升序补给 alloc < demand 的桩（确定性）。
 *      不变量：sum(alloc) <= avail、alloc_i <= demand_i、
 *        charge_alloc_total_w = sum(alloc)。
 *
 * 资源口径：无堆分配、无全局可写状态、输出缓冲调用方提供；输入有界并
 * 校验，越界不截断（坏数据计数并排除 / 指令无效 / 返回错误码）；全部
 * 中间量 int64（充电公平分配乘积 <= 1e8 * int32 上限，不溢出）。
 */
#ifndef TAIQU_PACK_H
#define TAIQU_PACK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

#define TAIQU_PACK_MAX_METERS 512u
#define TAIQU_PACK_MAX_INVERTERS 128u
#define TAIQU_PACK_MAX_CHARGERS 128u
#define TAIQU_PACK_MAX_CURRENT_MA 2000000  /* 2000 A */
#define TAIQU_PACK_MAX_METER_WH 1000000000LL
#define TAIQU_PACK_MIN_VOLTAGE_DV 1000
#define TAIQU_PACK_MAX_VOLTAGE_DV 3000
#define TAIQU_PACK_MAX_DEVICE_W 100000000 /* rated_w / demand_w 上限 */

typedef enum {
    TAIQU_PACK_OK = 0,
    TAIQU_PACK_ERR_NULL = -1,
    TAIQU_PACK_ERR_RANGE = -2,  /* count 超上限或坏数据边界（base_load<0） */
    TAIQU_PACK_ERR_CONFIG = -3, /* 配置不一致 */
} taiqu_pack_status_t;

typedef enum {
    TAIQU_PACK_POLICY_PRIORITY = 0, /* 按 priority 降序分配 */
    TAIQU_PACK_POLICY_FAIR = 1,     /* 按需求比例公平分配 */
} taiqu_pack_policy_t;

/* taiqu_pack_output_t.flags 位定义。 */
#define TAIQU_PACK_FLAG_LOSS_INSUFFICIENT 0x01u
#define TAIQU_PACK_FLAG_NEGATIVE_LOSS 0x02u
#define TAIQU_PACK_FLAG_UNBALANCE_INVALID 0x04u
#define TAIQU_PACK_FLAG_PV_CMD_INVALID 0x08u
#define TAIQU_PACK_FLAG_CHARGE_OVERLOAD 0x10u
#define TAIQU_PACK_FLAG_CHARGE_BAD 0x20u

typedef struct {
    int32_t min_coverage_permille; /* 0..1000 */
    int32_t v_watt_start_dv;       /* V1 */
    int32_t v_watt_stop_dv;        /* V2 */
    int32_t v_pf1_dv;
    int32_t pf1_permille; /* -1000..-800 */
    int32_t v_pf2_dv;
    int32_t pf2_permille; /* -1000..-800 */
    int32_t transformer_rated_w;
    int32_t reserve_permille; /* 0..900 */
    taiqu_pack_policy_t policy;
} taiqu_pack_config_t;

typedef struct {
    int64_t wh;
    uint8_t valid; /* 0 = 缺失；1 = 有读数（越界仍是坏表） */
} taiqu_pack_meter_t;

typedef struct {
    int32_t rated_w;
    int32_t voltage_dv;
    uint8_t valid;
} taiqu_pack_inverter_t;

typedef struct {
    int32_t demand_w;
    int32_t priority;
    uint8_t online;
} taiqu_pack_charger_t;

typedef struct {
    int64_t supply_wh;
    int32_t ia_ma;
    int32_t ib_ma;
    int32_t ic_ma;
    int32_t base_load_w; /* < 0 返回 ERR_RANGE */
    const taiqu_pack_meter_t *meters;
    uint32_t meter_count;
    const taiqu_pack_inverter_t *inverters;
    uint32_t inverter_count;
    const taiqu_pack_charger_t *chargers;
    uint32_t charger_count;
} taiqu_pack_input_t;

typedef struct {
    int32_t p_limit_w;
    int32_t pf_permille;
    uint8_t cmd_valid;
} taiqu_pack_pv_cmd_t;

typedef struct {
    uint32_t flags;
    int32_t loss_rate_permille;
    uint8_t loss_valid;
    int32_t coverage_permille;
    uint32_t meters_valid;
    uint32_t meters_bad;
    int32_t unbalance_permille;
    uint8_t unbalance_valid;
    int32_t heavy_phase; /* 0/1/2，-1 = 无 */
    int64_t pv_limit_total_w;
    uint32_t pv_cmds_valid;
    uint32_t pv_cmds_invalid;
    int64_t charge_avail_w;
    int64_t charge_alloc_total_w;
    uint32_t chargers_bad;
} taiqu_pack_output_t;

/** 填充文档化的起始默认配置（部署时按台区整定）。cfg 为 NULL 时无操作。 */
void taiqu_pack_config_default(taiqu_pack_config_t *cfg);

/**
 * 单窗口求值。
 * pv_cmds_out 长度 = inverter_count（inverter_count == 0 时可为 NULL）；
 * charge_alloc_out 长度 = charger_count（charger_count == 0 时可为 NULL）。
 *
 * 错误语义（fail-closed）：
 *   - cfg/in/out 为 NULL，或 count > 0 而对应数组/输出数组为 NULL：
 *     返回 ERR_NULL（out 非空时清零）；
 *   - 配置非法：返回 ERR_CONFIG，out 与两个输出数组全部清零；
 *   - count 超上限：返回 ERR_RANGE，out 清零；
 *   - base_load_w < 0：返回 ERR_RANGE，out 与两个输出数组清零。
 * 成功返回 OK；输入坏数据通过 flags / *_valid / *_bad 计数显式降级。
 */
taiqu_pack_status_t taiqu_pack_evaluate(const taiqu_pack_config_t *cfg,
                                        const taiqu_pack_input_t *in,
                                        taiqu_pack_pv_cmd_t *pv_cmds_out,
                                        int32_t *charge_alloc_out,
                                        taiqu_pack_output_t *out);

#ifdef __cplusplus
}
#endif

#endif /* TAIQU_PACK_H */
