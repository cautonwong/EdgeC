/**
 * @file iems_north_transport.h
 * @brief IEMS northbound IEC 104 wiring over infra/iec104_transport.
 *
 * The TCP listener + accept loop live in infra/iec104_transport; this file
 * owns the IEMS-specific session buses: per-client APCI isolation, the
 * contract connectivity table wiring and the slave source ops. The former
 * product-local iems_north_iec104.[ch] no longer exists.
 */
#ifndef IEMS_NORTH_TRANSPORT_H
#define IEMS_NORTH_TRANSPORT_H

#include <stdbool.h>

#include <uv.h>

#include "bus_orchestrator.h"
#include "datahub.h"
#include "edge_latest_value_port.h"
#include "iec104_transport.h"
#include "iems_node.h"
#include "iems_north_adapter.h"
#include "sqlite_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Concurrent APCI sessions: primary SCADA + commissioning tool + 2 spares. */
#define IEMS_IEC104_MAX_SESSIONS IEC104_TRANSPORT_MAX_SESSIONS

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
    unsigned char transport_storage[1024]; /**< caller storage for the infra handle */
    iec104_transport_t *transport;
    uv_loop_t *loop;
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

#endif /* IEMS_NORTH_TRANSPORT_H */
