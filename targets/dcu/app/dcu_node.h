/**
 * @file dcu_node.h
 * @brief DCU Edge Collector Domain Aggregate Root (Issue #375 / Clean Architecture)
 *
 * Encapsulates the Smart Meter Inventory, Poller Engine, Event Monitoring,
 * Storage Sink, and DataHub Shadow Bus into a single Aggregate Root.
 */

#ifndef DCU_NODE_H
#define DCU_NODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uv.h>

#include "datahub.h"
#include "dcu_event_monitor.h"
#include "dcu_inventory.h"
#include "dcu_poller.h"
#include "dcu_relay_map.h"
#include "dcu_router.h"
#include "dcu_soe_event_engine.h"
#include "dcu_storage.h"
#include "edge_composition_root.h"
#include "edge_latest_value_port.h"
#include "point_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dcu_node_s dcu_node_t;

typedef struct {
    const char *product_name;       /**< Product identifier, default "DCU" */
    const char *db_path;            /**< Path to SQLite digital twin database */
    /* Deprecated capacity hint. The point_store is always sized to the exact
     * DCU dense layout, DCU_APP_BASE + DCU_APP_SLOT_TOTAL. */
    size_t datahub_capacity;
    /* SHM 环形队列容量（消息条数）。与影子槽位是两回事：队列只要几千条就够，
     * 早先两者共用一个值，把影子容量压到 32768 只够 1024 只表。 */
    size_t ring_capacity;
    /* Caller-allocated latest-value backing; ownership transfers to the node. */
    point_store_t *point_store;
    point_slot_t *point_slots;
    uint32_t poll_interval_ms;      /**< Poller timer period in ms (default 1000) */
    poller_source_ops_t source_ops; /**< Injected physical/twin meter data source adapter */
} dcu_node_config_t;

/**
 * @brief Create and assemble a DCU Node Aggregate Root
 */
size_t dcu_node_storage_size(const dcu_node_config_t *cfg);

dcu_node_t *dcu_node_create_in(void *storage, size_t storage_size, uv_loop_t *loop,
                               const dcu_node_config_t *cfg);

/**
 * @brief Start the DCU Node polling loop and event engines
 */
int dcu_node_start(dcu_node_t *node);

/**
 * @brief Stop the DCU Node polling loop
 */
int dcu_node_stop(dcu_node_t *node);

/**
 * @brief 设置表计数据源（组合根在拿到 hub/inv 之后一次性交给聚合根）
 * @note 必须在 dcu_node_start() 之前调用：poller 每轮直接读该字段，运行期替换会
 *       丢掉旧源的 ctx（及其在途请求），故不做运行期热替换。
 */
void dcu_node_set_source_ops(dcu_node_t *node, poller_source_ops_t source_ops);

/**
 * @brief Perform a single polling pump cycle across active inventory
 */
int dcu_node_pump(dcu_node_t *node);

/**
 * @brief Access encapsulated Meter Inventory
 */
/**
 * @brief 聚合根唯一进件入口：驱动 decode 完直接调这里，不经 shadow 反查。
 *
 * @param slot_id   表在影子表中的稳定设备身份 slot_id（不是可变的档案下标）
 * @param proto_id  线上协议号(DLT645 的 DI / Modbus 寄存器号)；OAD 归属与 scale 由本层点表决定
 * @param raw       驱动解出的原始值字节（当前是 pipe_msg 的 double）
 * @param raw_len   raw 的字节数
 */
int dcu_node_record_reading(dcu_node_t *node, uint32_t slot_id, uint32_t proto_id,
                            const uint8_t *raw, size_t raw_len);

/** @brief 取走自上轮以来的落库条数（供轮次驱动用，取后清零） */
uint32_t dcu_node_take_saved(dcu_node_t *node);

dcu_inventory_t *dcu_node_get_inventory(dcu_node_t *node);

/**
 * @brief Access encapsulated Poller Engine
 */
dcu_poller_t *dcu_node_get_poller(dcu_node_t *node);

/**
 * @brief Access encapsulated Storage Sink
 */
dcu_storage_t *dcu_node_get_storage(dcu_node_t *node);

/**
 * @brief Access encapsulated DataHub event bus (no latest-value table)
 */
datahub_t *dcu_node_get_datahub(dcu_node_t *node);

/** @brief Process-private latest-value store and its consumer port. */
point_store_t *dcu_node_get_point_store(dcu_node_t *node);
const edge_latest_value_port_t *dcu_node_get_latest_value_port(dcu_node_t *node);

/**
 * @brief Access Composition Root Container
 */
edge_composition_container_t *dcu_node_get_container(dcu_node_t *node);

struct edge_api_s;
struct edge_api_s *dcu_node_get_edge_api(dcu_node_t *node);
void dcu_node_set_edge_api(dcu_node_t *node, struct edge_api_s *api);

/**
 * @brief Access Event Objects (Voltage Drop / Overcurrent)
 */
dcu_event_obj_t *dcu_node_get_event_3000(dcu_node_t *node);
dcu_event_obj_t *dcu_node_get_event_3005(dcu_node_t *node);

/** @brief 只读访问器：采样缝产生的停上电 SOE 事件（3011/3106）。 */
const dcu_soe_event_engine_t *dcu_node_get_soe_engine(const dcu_node_t *node);

/** App-attributed alarm raise/clear through the node's real SOE alarm engine. */
int dcu_node_app_alarm_raise(dcu_node_t *node, const char *source, const char *code,
                             const char *severity, const char *detail, uint64_t timestamp_ms);
int dcu_node_app_alarm_clear(dcu_node_t *node, const char *source, const char *code,
                             uint64_t timestamp_ms);
int dcu_node_app_alarm_clear_source(dcu_node_t *node, const char *source);

/**
 * @brief 领域事件类型定义 (微服务架构消息解耦)
 */
typedef enum {
    DCU_EVENT_TELEMETRY = 1,     /**< 实时遥测数据到达 */
    DCU_EVENT_VOLTAGE_DROP,      /**< 失压事件发生/消除 */
    DCU_EVENT_OVER_CURRENT,      /**< 过流事件发生/消除 */
    DCU_EVENT_REMOTE_TRIP,       /**< 远程拉闸/合闸动作事件 */
} dcu_event_type_t;

typedef struct {
    dcu_event_type_t type;
    char meter_addr[MAX_ADDR_LEN];
    uint32_t oad;
    double value;
    uint64_t timestamp_ns;
    bool is_alarm_active;
} dcu_domain_event_t;

typedef void (*dcu_event_handler_t)(const dcu_domain_event_t *event, void *user_data);

/**
 * @brief 注册微服务事件监听器 (对接微服务消息总线 / MQTT / IPC)
 */
int dcu_node_set_event_handler(dcu_node_t *node, dcu_event_handler_t handler, void *user_data);

/**
 * @brief 遥测输入领域方法 (In-Process Domain Method)
 * 适配器解析出 698/645 报文后直接调用此方法，更新聚合根状态并向事件总线广播
 */
int dcu_node_feed_meter_reading(dcu_node_t *node, const char *meter_addr, uint32_t oad,
                                double val, uint64_t ts_ns);

/**
 * @brief 下行控制领域方法 (Inbound Command Method)
 * 执行远程拉闸/合闸等安全控制，内置五防与权限前置校验，绝不走 DataHub 穿透
 *
 * trip=true 跳闸(1AH)、false 合闸允许(1BH)。控制帧由 645 驱动组，标准 7.13。
 * 返回 0 只表示前置检查通过且命令已提交，不是执行成功；done(status, user_data)
 * 在提交成功后恰好调用一次，status=0 当且仅当设备 9C 应答校验通过。
 */
int dcu_node_execute_control(dcu_node_t *node, const char *meter_addr, uint16_t control_oi,
                             bool trip, dcu_control_done_cb done, void *user_data);

/**
 * @brief 产品点位表：继电器 OAD → 表地址 + DO 通道（OI 8000 方法 129/130/131）。
 *
 * 表由聚合根拥有；未填时 129–131 查不到目标回 DAR 2，命中后真实 DO 执行未接线，
 * 仍回 DAR 5，不返回成功。返回 0 或 -1（地址为空/超长、表满）。
 */
int dcu_node_set_relay(dcu_node_t *node, uint32_t relay_oad, const char *meter_addr,
                       uint8_t do_channel);

/** @brief 查本节点的继电器映射；未命中返回 NULL。 */
const dcu_relay_entry_t *dcu_node_find_relay(const dcu_node_t *node, uint32_t relay_oad);

/** @brief Read-only view of the node's relay map (never NULL for a valid node). */
const dcu_relay_map_t *dcu_node_relay_map(const dcu_node_t *node);

/** Test/composition seam replacing edge_api_control in execute_control. */
typedef struct {
    void *ctx;
    int (*submit)(void *ctx, int bus_id, const char *protocol, uint32_t meter_idx,
                  const void *desc, size_t desc_len, dcu_control_done_cb done, void *user_data);
} dcu_control_port_t;

int dcu_node_set_control_port(dcu_node_t *node, dcu_control_port_t port);

/**
 * @brief Destroy the DCU Node and clean up all resources
 */
void dcu_node_destroy(dcu_node_t *node);

#ifdef __cplusplus
}
#endif

#endif /* DCU_NODE_H */
