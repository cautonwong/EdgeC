#ifndef DCU_NORTH_ADAPTER_H
#define DCU_NORTH_ADAPTER_H

#include <stddef.h>
#include <stdint.h>
#include <uv.h>

#include "edge_latest_value_port.h"
#include "edge_slave_plane.h"
#include "northbound_mgr.h"
#include "snf_manager.h"
#include "storage_ops.h"

#define DCU_NORTH_BUS 10

typedef struct datahub_s datahub_t;
typedef struct bus_orchestrator_s bus_orchestrator_t;
typedef struct dcu_node_s dcu_node_t;

/** 标量取数（同一张 OAD→类型表）；测试直接调用，运行时由 ops 注入。 */
int dcu_north_resolve_scalar(void *ctx, uint32_t oad, const void *desc, size_t desc_len,
                             edge_point_value_t *out);

/** @brief DCU SnF 持久化队列（D-41）：infra/storage SQLite adapter 的产品装配。 */
typedef struct {
    storage_driver_t *driver;
    snf_store_port_t port;
} dcu_north_snf_store_t;
/**
 * @brief 打开/关闭 SnF SQLite 队列（独立文件，避免与本地历史表争夺写者）。
 * 返回 0 成功；失败时 out 清零，调用方传 NULL store（诚实无 SnF）。
 */
int dcu_north_snf_open(uv_loop_t *loop, const char *db_path, dcu_north_snf_store_t *out);
void dcu_north_snf_close(dcu_north_snf_store_t *store);
/** @brief ACTION 入口：解 A.9 参数并交给对象表分派；测试直接调用。 */
int dcu_north_accept_action(void *ctx, uint32_t omd, const uint8_t *axdr, size_t axdr_len);

void dcu_north_slave_attach(uv_loop_t *loop, datahub_t *hub, bus_orchestrator_t *orch,
                            dcu_node_t *node);
void dcu_north_cloud_attach(datahub_t *hub, const edge_latest_value_port_t *latest_value,
                            const snf_store_port_t *snf_store);
void dcu_north_stop(void);
void dcu_north_destroy(void);
northbound_mgr_t *dcu_north_mgr(void);

#endif /* DCU_NORTH_ADAPTER_H */
