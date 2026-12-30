#ifndef DLMS_SCALER_UNIT_H
#define DLMS_SCALER_UNIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief DLMS/COSEM scaler_unit（Register 等接口类的属性 3）。
 *
 * A-XDR 编码为 structure{ integer scaler, enum unit }：
 *   02 02 0F <scaler:int8> 16 <unit:uint8>
 * 物理值 = raw × 10^scaler，unit 是 COSEM 单位枚举（IEC 62056-6-2
 * Table 5，如 27=W、30=Wh、33=A、35=V；以设备属性为准，codec 不查表）。
 *
 * 定点换算统一落到 micro 单位（物理值 × 10^6 的 int64），全程整数、
 * 溢出检查，除法四舍五入（half away from zero，与 698 侧
 * _scale_to_raw 的取整口径一致）。不走 double，避免固件侧浮点预算
 * 与二进制浮点表示误差进点表链路。
 */
typedef struct {
    int8_t scaler; /**< 10 的指数，可为负 */
    uint8_t unit;  /**< COSEM 单位枚举原值，codec 不解释 */
} dlms_scaler_unit_t;

/** A-XDR 编码长度（固定 6 字节）。 */
#define DLMS_SCALER_UNIT_AXDR_LEN 6

/**
 * @brief 解码 scaler_unit 的 A-XDR 结构。
 * @param consumed 成功时写入消费字节数（恒为 6）；可为 NULL
 * @return 0 成功；-1 参数非法、长度不足或标签不符
 */
int dlms_scaler_unit_decode(const uint8_t *buf, size_t len, size_t *consumed,
                            dlms_scaler_unit_t *out);

/**
 * @brief 编码 scaler_unit 为 A-XDR 结构（6 字节）。
 * @return 0 成功；-1 参数非法或 cap 不足
 */
int dlms_scaler_unit_encode(const dlms_scaler_unit_t *in, uint8_t *buf, size_t cap);

/**
 * @brief raw 定点换算：out_micro = raw × 10^(scaler+6)。
 * @return 0 成功；-1 参数非法或结果溢出 int64
 */
int dlms_scaler_apply_fixed(int64_t raw, int8_t scaler, int64_t *out_micro);

/**
 * @brief 逆换算：out_raw = micro / 10^(scaler+6)，四舍五入。
 * @return 0 成功；-1 参数非法或结果溢出 int64
 */
int dlms_scaler_unapply_fixed(int64_t micro, int8_t scaler, int64_t *out_raw);

#ifdef __cplusplus
}
#endif

#endif /* DLMS_SCALER_UNIT_H */
