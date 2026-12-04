/**
 * @file iems_north_iec104.h
 * @brief IEMS 北向 IEC104 服务端：TCP 监听 + 多客户端隔离 APCI 会话
 *
 * 与 UDS 的 Modbus 北向同一套机制：accept 后 dup fd、attach_io，从站取数由
 * 产品实现。IEC104 的点位标识是 (type_id << 24) | ioa，静态点表在
 * iems_driver_adapter.c。
 *
 * W2-03：>=2 个并发隔离会话（主 SCADA + 调试工具）。每个 TCP 客户端占用一个
 * 独立从站 bus（独立 SlaveEngine + session_manager），因此 APCI 发送/接收
 * 序号、传送激活标记与 t1/t3 计时互不干扰；一个客户端断链不会复位另一个。
 * 主站在同一个 2404 端口接入，会话槽位由首个空闲槽决定。
 */

#ifndef IEMS_NORTH_IEC104_H
#define IEMS_NORTH_IEC104_H

#include <stdbool.h>
#include <uv.h>

#include "bus_orchestrator.h"
#include "datahub.h"
#include "edge_latest_value_port.h"
#include "iems_node.h"
#include "iems_north_adapter.h"
#include "sqlite_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Concurrent APCI sessions: primary SCADA + commissioning tool + 2 spares. */
#define IEMS_IEC104_MAX_SESSIONS 4

/** Dynamic bus ids for sessions 1..3; contract bus ids are < IEMS_MAX_VBUS(32). */
#define IEMS_IEC104_AUX_BUS_BASE 56

/* One isolated link. `src` must stay first: the driver hands close_link the
 * source ctx pointer and this module recovers the link by that address. */
typedef struct {
    iems_iec104_source_ctx_t src;
    int bus_id;
    int fd;
    bool bus_ready;
    bool stale;
    struct io_handle_s *io;
} iems_iec104_link_t;

typedef struct {
    uv_tcp_t *srv;
    datahub_t *hub;
    bus_orchestrator_t *orch;
    iems_iec104_source_ctx_t src; /**< session-0 source view (legacy callers) */
    int bus_id;                   /**< contract IEC104 bus; -1 = 未接线 */
    int port;                     /**< 监听端口；传 0 时为内核分配的临时端口 */
    iems_iec104_link_t links[IEMS_IEC104_MAX_SESSIONS];
} iems_north_iec104_t;

/**
 * @brief 按契约表接线 IEC104 北向从站并开始监听 TCP。
 *
 * 契约表里 category=NORTHBOUND、type=IEC104 的总线会 setup_slave 并注入
 * source ops；只有第一条绑定端口（当前产品只有一个 2404 端点）。另外为并发
 * 会话预留 IEMS_IEC104_MAX_SESSIONS-1 个辅助从站 bus。
 *
 * @param host 绑定地址；NULL/空 = 0.0.0.0
 * @param port 端口；0 = 临时端口（测试用）
 * @return 0 成功（含契约表无 IEC104 条目）；<0 参数非法或绑定失败
 */
int iems_north_iec104_init(iems_north_iec104_t *l, uv_loop_t *loop, datahub_t *hub,
                           const edge_latest_value_port_t *latest_value, bus_orchestrator_t *orch,
                           iems_node_t *node, sqlite_svc_t *db, const char *host, int port);

void iems_north_iec104_close(iems_north_iec104_t *l);

#ifdef __cplusplus
}
#endif

#endif  // IEMS_NORTH_IEC104_H
