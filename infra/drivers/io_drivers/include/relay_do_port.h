/**
 * @file relay_do_port.h
 * @brief 继电器/DO 驱动适配器：把 `edge_relay_command_t` 落到真实或 HIL DO，
 * 并以回读验证执行结果（OI 8000 M129/130/131 的下半段）。
 */
#ifndef RELAY_DO_PORT_H
#define RELAY_DO_PORT_H
#include <stdbool.h>
#include <stdint.h>
#include "edge_relay_port.h"
#ifdef __cplusplus
extern "C" {
#endif
/** 硬件/HIL 后端：写一个 DO 通道并回读；0 仅当回读与目标状态一致。 */
typedef struct {
    void *ctx;
    int (*set_do)(void *ctx, const char *meter_addr, uint8_t channel, bool on);
} relay_do_backend_t;
typedef struct {
    relay_do_backend_t backend;
} relay_do_port_t;
/** @brief 用调用方给的后端装配端口；backend 为 NULL 时端口拒绝执行。 */
void relay_do_port_init(relay_do_port_t *port, const relay_do_backend_t *backend);
/** @brief `edge_relay_port_t.execute` 形状：执行并按回读结果返回 0/非 0。 */
int relay_do_port_execute(void *ctx, const edge_relay_command_t *cmd);
/**
 * @brief sysfs GPIO 后端：`<base>/relay<channel>/value`，写后立即回读校验。
 * 目录不存在返回 -1（调用方据此不注入端口，保持 HW_GATED fail-closed）。
 * `base` 由调用方拥有，存活期必须不短于端口（后端直接持有该指针）。
 */
int relay_do_sysfs_backend_init(relay_do_backend_t *out, const char *base);
#ifdef __cplusplus
}
#endif
#endif /* RELAY_DO_PORT_H */
