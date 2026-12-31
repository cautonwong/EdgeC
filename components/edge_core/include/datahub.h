#ifndef EDGE_DATAHUB_H
#define EDGE_DATAHUB_H

#include <stdalign.h>
#include <stdatomic.h>

typedef struct uv_loop_s uv_loop_t;

#include "contract_data_types.h"
#include "pipe_msg.h"
#include "datahub_ops.h"

#define DATAHUB_STORAGE_BYTES 45056

typedef struct {
    alignas(max_align_t) uint8_t raw[DATAHUB_STORAGE_BYTES];
} datahub_storage_t;

struct net_buf_pool;

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 测点映射回调 (支持实例寻址)
 */
typedef int (*datahub_tag_map_cb_v2)(uint32_t tag_id, uint32_t device_id);

/**
 * @brief 测点映射回调
 */
typedef int (*datahub_tag_map_cb)(uint32_t tag_id);

/**
 * @brief 唤醒过滤回调 (Phase 3 优化)
 */
typedef bool (*datahub_wakeup_filter_cb)(int index);

/**
 * @brief Minimal wakeup port (Decision A3): the hub never sees an event-loop
 *        handle; adapters bind the concrete uv_async_send in private code.
 */
typedef void (*edge_wakeup_fn)(void *ctx);

typedef struct {
    uint32_t tag_id;
    int fd;
    void *ptr;
    size_t len;
} datahub_ref_t;

#define DATAHUB_MAX_SUBSCRIBERS 64
#define EDGE_DEVICE_ANY 0xFFFFFFFF

/**
 * @brief 细粒度数据更新回调 (Zero-Copy)
 */
typedef void (*datahub_event_cb)(datahub_t *hub, const pipe_msg_t *msg, void *user_ctx);

/**
 * @brief 订阅过滤条件
 */
typedef struct {
    uint32_t tag_id;            /**< 精确测点 ID (0 表示使用掩码或范围) */
    uint32_t tag_mask;          /**< 测点位掩码过滤 (如 0xFFFF0000) */
    uint32_t domain_mask;       /**< 域掩码 (如 DOMAIN_TELEMETRY | DOMAIN_ALARM) */
    uint32_t device_id;         /**< 目标设备 ID (EDGE_DEVICE_ANY = 0xFFFFFFFF 表示通配) */
    bool notify_on_change_only; /**< 仅在值发生物理改变时触发 (Deadband / RBE) */
    double deadband;            /**< 死区绝对变化阈值 */
} datahub_sub_filter_t;

typedef struct {
    int sub_id;
    bool active;
    datahub_sub_filter_t filter;
    datahub_event_cb callback;
    void *user_ctx;
    pipe_msg_t last_notified_msg;
    bool has_last_msg;
} datahub_subscriber_entry_t;



/**
 * @brief Initialize the process-private DataHub event bus.
 *
 * The hub owns a sealed memfd ring of POD-only stream_event_t slots and the
 * in-process subscription engine. Latest values are not stored here: products
 * instantiate the caller-allocated point_store and inject its port.
 */
int datahub_init(datahub_t *hub, uv_loop_t *loop, const char *name, uint32_t slots,
                 const edge_tag_meta_t *metadata, uint32_t metadata_len,
                 struct net_buf_pool *io_pool);

/**
 * @brief [ADR-0005] 初始化 DataHub (配置驱动, DDS backend or SHM event bus)
 */
int datahub_init_with_config(datahub_t *hub, uv_loop_t *loop, const datahub_config_t *config,
                             const edge_tag_meta_t *metadata, uint32_t metadata_len,
                             struct net_buf_pool *io_pool);

void datahub_destroy(datahub_t *hub);
int datahub_publish(datahub_t *hub, const pipe_msg_t *msg);
int datahub_register_ref(datahub_t *hub, uint32_t tag_id, int fd, size_t len);

void datahub_subscribe(datahub_t *hub, datahub_on_data_cb cb, void *user_data);

/**
 * @brief [ARCH-DEEP-01] 订阅指定测点精确更新 (Zero-Copy Callback)
 * @return 订阅句柄 sub_id (>= 0)，失败返回负数错误码
 */
int datahub_subscribe_tag(datahub_t *hub, uint32_t tag_id, datahub_event_cb cb, void *user_ctx);

/**
 * @brief [ARCH-DEEP-01] 订阅指定数据域更新
 */
int datahub_subscribe_domain(datahub_t *hub, uint32_t domain_mask, datahub_event_cb cb, void *user_ctx);

/**
 * @brief [ARCH-DEEP-01] 细粒度组合条件订阅 (过滤、死区、变位上送)
 */
int datahub_subscribe_filtered(datahub_t *hub, const datahub_sub_filter_t *filter,
                               datahub_event_cb cb, void *user_ctx);

/**
 * @brief [ARCH-DEEP-01] 注销细粒度订阅
 */
int datahub_unsubscribe(datahub_t *hub, int sub_id);

/**
 * @brief [ADR-0005] 获取 Backend 统计信息
 */
int datahub_get_stats(datahub_t *hub, datahub_backend_stats_t *stats);
/* Backend adapter API: infra backends register themselves and record counters
 * without reaching into datahub_t. */
void datahub_backend_bind(datahub_t *hub, datahub_backend_type_t type,
                          const datahub_ops_t *ops, void *backend_ctx);
void *datahub_backend_ctx(const datahub_t *hub);
void datahub_backend_unbind(datahub_t *hub);
void datahub_backend_reset_counters(datahub_t *hub);
void datahub_backend_count_publish(datahub_t *hub);
void datahub_backend_count_tx(datahub_t *hub, uint64_t count);
void datahub_backend_count_rx(datahub_t *hub, uint64_t count);
void datahub_backend_count_drop(datahub_t *hub);
void datahub_backend_set_legacy(datahub_t *hub, datahub_on_data_cb cb, void *user_data);
void datahub_backend_get_stats(const datahub_t *hub, datahub_backend_stats_t *stats);


/**
 * @brief [ADR-0001] 启动 DataHub Metrics 定时上报（100ms 高频环）
 */
int datahub_start_metrics(datahub_t *hub);

/**
 * @brief [ADR-0001] 停止 Metrics 上报
 */
void datahub_stop_metrics(datahub_t *hub);

// 监听器管理 (由 StreamEngine 等使用)
int datahub_add_listener(datahub_t *hub, edge_wakeup_fn wakeup, void *ctx);
int datahub_remove_listener(datahub_t *hub, edge_wakeup_fn wakeup, void *ctx);

uint32_t datahub_get_metadata_count(datahub_t *hub);

/*
 * [Aggregate encapsulation] These accessors used to be `static inline` in this header
 * and dereferenced internal fields directly, which published the aggregate layout to
 * every includer. They live in datahub.c now (#413).
 */
const edge_tag_meta_t *datahub_get_metadata_by_index(datahub_t *hub, uint32_t index);
const edge_tag_meta_t *datahub_get_metadata_by_tag(datahub_t *hub, uint32_t tag_id);

/** @brief Event loop the hub was initialised with (#413). */
uv_loop_t *datahub_get_loop(datahub_t *hub);

/**
 * @brief [DDD 聚合根安全封装] 从 DataHub 环形缓冲区读取下一条消息
 */
int datahub_read_ring(datahub_t *hub, uint64_t *inout_seq, pipe_msg_t *out_msg);

/**
 * @brief [DDD 聚合根安全封装] 向 DataHub 环形缓冲区写入一条消息
 */
int datahub_write_ring(datahub_t *hub, const pipe_msg_t *msg);

/**
 * @brief [DDD 聚合根安全封装] 获取 DataHub 环形缓冲区的文件描述符
 */
int datahub_get_ring_fd(datahub_t *hub);

/**
 * @brief [DDD 聚合根安全封装] 获取 DataHub 环形缓冲区写入总计数
 */
uint64_t datahub_get_ring_total_writes(const datahub_t *hub);

/**
 * @brief [DDD 聚合根安全封装] 获取 DataHub 环形缓冲区当前序列号
 */
uint64_t datahub_get_ring_seq(const datahub_t *hub);

/**
 * @brief [DDD 聚合根安全封装] 绑定网络/IO 缓冲池到 DataHub
 */
int datahub_bind_io_pool(datahub_t *hub, struct net_buf_pool *pool);

/**
 * @brief [DDD 聚合根安全封装] 获取 DataHub 绑定的 IO 缓冲池引用
 */
struct net_buf_pool *datahub_get_io_pool(const datahub_t *hub);

/**
 * @brief [DDD 聚合根安全封装] 获取当前注册的监听器数量
 */
uint32_t datahub_get_listener_count(const datahub_t *hub);

#ifdef __cplusplus
}
#endif

#endif
