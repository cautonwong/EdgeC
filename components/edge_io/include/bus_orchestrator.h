#ifndef BUS_ORCHESTRATOR_H
#define BUS_ORCHESTRATOR_H

#include <stdint.h>

#include "arbiter.h"
#include "contract_data_types.h"
#include "edge_bus_datahub_port.h"
#include "edge_io_guard_port.h"
#include "edge_slave_plane.h"
#include "io_executor.h"
#include "edge_driver_session_port.h"

#include <stddef.h>
#include <stdalign.h>

typedef struct bus_orchestrator_s bus_orchestrator_t;

typedef struct {
    alignas(max_align_t) uint8_t raw[4096];
} bus_orchestrator_storage_t;

/** 从站响应单独的小池：容纳 EDGE_SLAVE_AXDR_MAX 的 A-XDR 加 698 帧开销。
 *  共享池的 4096 B 装不下 106 项对象列表（4306 B + 帧 = 4328 B）；32 × 10496 B
 *  约 328 KB，避免把 8192 × 4096 的共享池抬到约 85 MB。 */
#define BUS_SLAVE_POOL_COUNT 32u
#define BUS_SLAVE_POOL_BUF_SIZE (EDGE_SLAVE_AXDR_MAX + 256u)

typedef struct {
    uint32_t tag_netbuf_total;
    uint32_t tag_netbuf_free;
    uint32_t tag_netbuf_peak;
    uint32_t tag_netbuf_leak;
} bus_orch_monitor_tags_t;

bus_orchestrator_t *bus_orchestrator_create_in(bus_orchestrator_storage_t *storage,
                                               const edge_bus_datahub_port_t *bus, arbiter_t *arb,
                                               const edge_driver_session_port_t *driver_port,
                                               int max_buses, uint32_t pool_size, uint32_t buf_size);

/** 注入遥测守卫端口（组合根提供）。对已创建的忙碌引擎同样生效。 */
void bus_orchestrator_set_guard_port(bus_orchestrator_t *ctx,
                                     const edge_io_guard_port_t *guard);

/** 该编排器当前注入的守卫端口（诊断/隔离测试用）。 */
const edge_io_guard_port_t *bus_orchestrator_get_guard_port(const bus_orchestrator_t *ctx);

void bus_orchestrator_set_monitor_tags(bus_orchestrator_t *ctx,
                                       const bus_orch_monitor_tags_t *tags);

int bus_orchestrator_attach_io(bus_orchestrator_t *ctx, int bus_id, io_handle_t *io);

/* [ADR-002 S3-0] 注入从站面端口（取当前值 / 收写入值）。
 * request-native 驱动的 req_slave_exchange 用它；驱动自己不认识点位模型。
 * 组合根在 setup_slave 之后调用。 */
int bus_orchestrator_set_slave_source(bus_orchestrator_t *ctx, int bus_id,
                                      const edge_slave_source_ops_t *ops, void *user_ctx);

io_handle_t *bus_orchestrator_get_io(bus_orchestrator_t *ctx, int bus_id);

const edge_bus_datahub_port_t *bus_orchestrator_get_bus_port(bus_orchestrator_t *ctx);

/**
 * @brief 配置总线为 Master 模式并注入契约
 */
int bus_orchestrator_setup_master(bus_orchestrator_t *ctx, int bus_id, const char *protocol,
                                  uint32_t device_id);

/**
 * @brief 配置总线为 Slave 模式并注入契约
 */
int bus_orchestrator_setup_slave(bus_orchestrator_t *ctx, int bus_id, const char *protocol,
                                 uint32_t device_id);

/**
 * @brief 向已有的从站总线添加额外的协议支持 (多协议混跑)
 */
int bus_orchestrator_add_slave_protocol(bus_orchestrator_t *ctx, int bus_id, const char *protocol,
                                        uint32_t device_id);

/**
 * @brief 提交业务指令到仲裁器
 */
int bus_orchestrator_submit_cmd(bus_orchestrator_t *ctx, int bus_id, cmd_msg_t *cmd);

int bus_orchestrator_run(bus_orchestrator_t *ctx);

/**
 * @brief [Aetheris] 触发编排器重载配置
 */
void bus_orchestrator_trigger_reload(bus_orchestrator_t *ctx);

/**
 * @brief 获取总线管理的内存池 (用于注入 DataHub 监控)
 */
struct net_buf_pool *bus_orchestrator_get_pool(bus_orchestrator_t *ctx);

/**
 * @brief 销毁编排器实例
 * @note audit_timer 内嵌在 bus_orchestrator_storage_t 中，destroy 通过 uv_close
 *       异步关闭。调用方若要释放或复用 storage，必须先排空事件循环
 *       （uv_run(loop, UV_RUN_NOWAIT)），否则 libuv 关闭路径会访问已释放内存。
 */
void bus_orchestrator_destroy(bus_orchestrator_t *ctx);

#endif
