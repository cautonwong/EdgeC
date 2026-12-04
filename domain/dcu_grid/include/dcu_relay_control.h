/**
 * @file dcu_relay_control.h
 * @brief OI 8000 继电器控制决策（DL/T 698.45 表 A.9 方法 129/130/131）。
 *
 * 纯领域：只把方法语义归一成"跳闸/合闸"命令，不碰总线、内存、日志。
 * 目标解析（继电器 OAD → 表地址 + DO 通道）是产品点位表数据，由调用方给出。
 */
#ifndef DCU_RELAY_CONTROL_H
#define DCU_RELAY_CONTROL_H
#include "edge_relay_port.h"
#ifdef __cplusplus
extern "C" {
#endif
/** 无告警输出：M127/M128 产品不执行（表 A.9 告警方法）。 */
#define DCU_RELAY_UNSUPPORTED (-1)
/** 目标未映射/无真实 DO 通道：按 HW_GATED 失败关闭。 */
#define DCU_RELAY_HW_GATED (-2)

/**
 * @brief 把 A.9 方法归一成继电器命令。
 *
 * @param method    129 跳闸、130 合闸允许、131 明文合闸；127/128 返回
 *                  DCU_RELAY_UNSUPPORTED。
 * @param relay_oad 表 A.9 参数里的继电器 OAD。
 * @param meter_addr 点位表解析出的目标表地址；NULL 返回 DCU_RELAY_HW_GATED。
 * @param do_channel 目标 DO 通道。
 * @param out       输出命令（调用方持有）。
 * @return 0 成功；DCU_RELAY_UNSUPPORTED / DCU_RELAY_HW_GATED。
 */
int dcu_relay_control_plan(uint8_t method, uint32_t relay_oad, const char *meter_addr,
                           uint8_t do_channel, edge_relay_command_t *out);
#ifdef __cplusplus
}
#endif
#endif /* DCU_RELAY_CONTROL_H */
