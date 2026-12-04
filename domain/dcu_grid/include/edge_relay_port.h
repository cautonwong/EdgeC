/**
 * @file edge_relay_port.h
 * @brief 继电器/DO 执行端口（消费者定义，领域与驱动层共用）。
 *
 * OI 8000 方法 129/130/131 的 A.9 参数用继电器 OAD 寻址；产品点位表把它解析成
 * 表地址 + DO 通道。领域只产生"跳闸/合闸"命令，真实写与回读验证由驱动适配器
 * 实现；`execute` 返回 0 当且仅当回读确认了目标状态。
 */
#ifndef EDGE_RELAY_PORT_H
#define EDGE_RELAY_PORT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef enum {
    EDGE_RELAY_TRIP = 0,  /* 分闸/跳闸（A.9 M129） */
    EDGE_RELAY_CLOSE = 1  /* 合闸（A.9 M130/M131） */
} edge_relay_action_t;
typedef struct {
    uint32_t relay_oad;   /* 表 A.9 的继电器 OAD */
    uint16_t control_oi;  /* 控制对象 OI（8000） */
    uint8_t method;       /* A.9 方法号 129/130/131 */
    uint8_t do_channel;   /* 目标 DO 通道 */
    char meter_addr[32];  /* 目标表地址（产品点位表给出） */
    edge_relay_action_t action;
} edge_relay_command_t;
typedef struct {
    void *ctx;
    /**
     * @brief 执行一条继电器命令并回读验证。
     * @return 0 = 已执行且回读一致；非 0 = 未执行/验证失败（调用方 fail-closed）。
     */
    int (*execute)(void *ctx, const edge_relay_command_t *cmd);
} edge_relay_port_t;
#ifdef __cplusplus
}
#endif
#endif /* EDGE_RELAY_PORT_H */
