/**
 * @file dcu_698_demand.h
 * @brief DL/T 698.45 Class 2 最大需量（OI 0x1010..0x1013 / 0x1020..0x1023 / 0x1030..0x1033 /
 *        0x1040..0x1043）15 分钟滑差需量计算引擎。
 *
 * 15 × 1 分钟子周期的静态环形窗口；每个子周期内样本取均值，窗口内 15 个连续分钟均有样本时
 * 滑差需量 = 15 个子周期均值的平均。需量值越过当前最大值才更新“总 + 4 费率”最大需量与发生时标。
 * 零动态内存。
 */

#ifndef DCU_698_DEMAND_H
#define DCU_698_DEMAND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DCU_DEMAND_WINDOW_MIN 15
#define DCU_DEMAND_MAX_METERS 16
#define DCU_DEMAND_CHANNELS 16
#define DCU_DEMAND_TARIFFS 4
/** 最大需量条目：0 = 总，1..4 = 费率 1..4。 */
#define DCU_DEMAND_ENTRIES (DCU_DEMAND_TARIFFS + 1)
/** 编码值单位：0.0001 kW（换算 -4），A-XDR double-long-unsigned。 */
#define DCU_DEMAND_SCALE 10000.0

/** @brief OI 是否属于 Class 2 最大需量（0x1010..0x1013 等 16 个）。 */
bool dcu_698_demand_is_oi(uint16_t oi);

/** @brief 复位：meter_slot < 0 清全部电表；否则只清该电表（窗口与最大需量）。 */
void dcu_698_demand_reset(int meter_slot);

/**
 * @brief 注入 1 个功率样本（kW，须为有限非负数）。
 *
 * tariff_idx 0..3 对应费率 1..4；ts_s 不得早于该通道已见的最新分钟。
 * 成功返回 0；非法参数、乱序时间返回 -1。
 */
int dcu_698_demand_ingest(int meter_slot, uint16_t oad_class, double power_kw, uint8_t tariff_idx,
                          uint64_t ts_s);

/**
 * @brief 读取最大需量；entry 0 = 总，1..4 = 费率。ts_s 为 0 表示尚无发生时间。
 */
int dcu_698_demand_get(int meter_slot, uint16_t oad_class, uint8_t entry, double *max_kw,
                       uint64_t *ts_s);

/**
 * @brief 编码属性 2：array[5] { structure { double-long-unsigned 值, date_time_s | NULL } }。
 * 无发生时间时时标编为 NULL(00)，不伪造。oad 的属性号必须为 2。
 */
int dcu_698_demand_encode_attr(int meter_slot, uint32_t oad, uint8_t *buf, size_t cap, size_t *len);

/**
 * @brief 对象表表驱动 A-XDR 读取（attr 2）；槽位 0 为终端计量点。
 *
 * A1/A3 属类定义但未实现 → DAR 5；未定义属性号 → DAR 4；编码失败 → DAR 2。
 */
struct dcu_698_object_s;
int dcu_698_demand_read_axdr(const struct dcu_698_object_s *obj, uint32_t oad, uint8_t *buf,
                             size_t cap, size_t *len);

#ifdef __cplusplus
}
#endif

#endif
