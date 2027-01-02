#ifndef DCU_EVENT_MONITOR_H
#define DCU_EVENT_MONITOR_H

#include "dcu_router.h"
#include "edge_latest_value_port.h"
#include "stream_engine.h"

// === [Consumer-Defined Interfaces] ===
typedef struct {
    void* ctx;
    /* start_time/end_time 是墙钟 UNIX 整秒；end_time 为 0 表示未结束。 */
    int (*archive_event)(void* ctx, const char* addr, uint16_t event_code, uint64_t start_time,
                         uint64_t end_time, float snapshot_val);
    int (*archive_freeze)(void* ctx, const char* addr, uint32_t freeze_oad, uint64_t freeze_time,
                          uint32_t src_oad, double value);
} event_sink_ops_t;

/**
 * @brief Caller-owned storage for stage_event_monitor (#412).
 *
 * Measured on x86_64 gcc 2027-01-02: monitor ctx = 221208 B
 * (2 * MAX_METERS * 3 uint64 timers = 196608 B, 2 * MAX_METERS * 3 bool trigger
 * flags = 24576 B, 3 pointers, alignment) plus the 2496 B pipeline_stage_t node
 * = 223704 B; rounded up to 223712 B. The implementation keeps
 * `_Static_assert(node_offset + sizeof(ctx) <= sizeof(stage_event_monitor_storage_t))`.
 *
 * Ownership follows pipeline_stage_storage_t: storage outlives any attached
 * pipeline node; the node is node_pooled so the engine never frees it; detach
 * the stage before reusing storage.
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[223712];
} stage_event_monitor_storage_t;

/**
 * @brief 创建失压/过流流式监控判定算子 (stage_event_monitor)
 * @param inv 集中器档案指针 (经聚合根生命周期持有)
 * @param evt_3000 失压事件对象内存指针 (用于读取实时契约参数)
 * @param evt_3005 过流事件对象内存指针
 */
pipeline_stage_t* stage_event_monitor_create(dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                             dcu_event_obj_t* evt_3005);

/**
 * @brief Caller-allocated stage_event_monitor placement constructor (#412).
 * NULL storage returns NULL; params are not rejected (legacy permits NULL).
 */
pipeline_stage_t* stage_event_monitor_create_in(stage_event_monitor_storage_t* storage,
                                                dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                                dcu_event_obj_t* evt_3005);

/**
 * @brief 创建事件快照追加与主动上报算子 (stage_event_logger)
 */
pipeline_stage_t* stage_event_logger_create(dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                            dcu_event_obj_t* evt_3005, datahub_t* hub,
                                            event_sink_ops_t sink_ops);

/**
 * @brief Caller-allocated stage_event_logger placement constructor (#412).
 * Uses pipeline_stage_storage_t (logger ctx fits in storage_state); NULL
 * storage returns NULL; cleanup_state is NULL.
 */
pipeline_stage_t* stage_event_logger_create_in(pipeline_stage_storage_t* storage,
                                               dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                               dcu_event_obj_t* evt_3005, datahub_t* hub,
                                               event_sink_ops_t sink_ops);

/**
 * @brief 创建日冻结定期快照算子 (stage_periodic_freeze)
 */
pipeline_stage_t* stage_periodic_freeze_create_ex(dcu_inventory_t* inv, datahub_t* hub,
                                                  const edge_latest_value_port_t* latest_value,
                                                  event_sink_ops_t sink_ops);

#endif  // DCU_EVENT_MONITOR_H
