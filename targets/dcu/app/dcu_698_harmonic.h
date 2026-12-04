/**
 * @file dcu_698_harmonic.h
 * @brief DL/T 698.45 Class 5 谐波含有率（0x200D 电压 / 0x200E 电流）静态适配器。
 *
 * 每 OI 每相保存一份 `dcu_harmonic_analysis_t` 快照与已采样标志；采样通过
 * `dcu_698_harmonic_update` 端口注入，A2/A3/A4 编码为 A-XDR array[30]（2..31 次，
 * 单位 0.01%）。未采样时回 DAR 5，绝不伪造全零谐波。零动态内存。
 */

#ifndef DCU_698_HARMONIC_H
#define DCU_698_HARMONIC_H

#include <stddef.h>
#include <stdint.h>

#include "dcu_698_object_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DCU_698_HARMONIC_OI_VOLTAGE 0x200Du
#define DCU_698_HARMONIC_OI_CURRENT 0x200Eu
#define DCU_698_HARMONIC_PHASES 3u

/** @brief 清零两个 OI 三相的快照与已采样标志。 */
void dcu_698_harmonic_reset(void);

/**
 * @brief 注入一相谐波采样并计算含有率。
 *
 * @param oi 0x200D 或 0x200E；phase_idx 0..2 对应 A/B/C 相。
 * @param components 长度 >= 32 的谐波分量数组，下标 2..31。
 * 成功返回 0；OI/相序非法或分量无效返回 -1，且不改变已采样标志。
 */
int dcu_698_harmonic_update(uint16_t oi, uint8_t phase_idx, double fundamental,
                            const double *components);

/**
 * @brief 编码 A2/A3/A4 为 array[30] of long（0x01 0x1E + 30 × 0x10 hi lo）。
 *
 * 未定义属性回 `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）；已定义但未实现属性（A1/A5/A6）
 * 或对应相未采样回 `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5）。
 */
int dcu_698_harmonic_read_axdr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                               size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* DCU_698_HARMONIC_H */
