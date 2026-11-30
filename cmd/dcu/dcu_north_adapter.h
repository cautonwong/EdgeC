#ifndef DCU_NORTH_ADAPTER_H
#define DCU_NORTH_ADAPTER_H

#include <stddef.h>
#include <stdint.h>
#include <uv.h>

#include "edge_slave_plane.h"
#include "northbound_mgr.h"

#define DCU_NORTH_BUS 10

typedef struct datahub_s datahub_t;
typedef struct bus_orchestrator_s bus_orchestrator_t;
typedef struct dcu_node_s dcu_node_t;

/** 标量取数（同一张 OAD→类型表）；测试直接调用，运行时由 ops 注入。 */
int dcu_north_resolve_scalar(void *ctx, uint32_t oad, const void *desc, size_t desc_len,
                             edge_point_value_t *out);

/** @brief ACTION 入口：解 A.9 参数并交给对象表分派；测试直接调用。 */
int dcu_north_accept_action(void *ctx, uint32_t omd, const uint8_t *axdr, size_t axdr_len);

/** @brief ACTION 应答数据：取走紧随 accept_action 暂存的 A-XDR Data（F001 M9）。 */
int dcu_north_action_result(void *ctx, uint32_t omd, uint8_t *buf, size_t cap, size_t *len);

void dcu_north_slave_attach(uv_loop_t *loop, datahub_t *hub, bus_orchestrator_t *orch,
                            dcu_node_t *node);
void dcu_north_cloud_attach(datahub_t *hub);
void dcu_north_stop(void);
void dcu_north_destroy(void);
northbound_mgr_t *dcu_north_mgr(void);

#endif /* DCU_NORTH_ADAPTER_H */
