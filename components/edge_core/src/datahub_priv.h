#ifndef DATAHUB_PRIV_H
#define DATAHUB_PRIV_H

#include <stdbool.h>

#include <uv.h>

#include "datahub.h"
#include "shmring.h"

/* [ADR-0001] Metric registry. The DataHub aggregate owns it: registration
 * happens during init and is read only by edge_metrics.c. */
#define MAX_METRICS 128
typedef struct {
    uint32_t tag_id;
    char name[64];
    char desc[128];
    bool registered;
} metric_entry_t;

struct datahub_s {
    datahub_backend_type_t backend_type;
    const datahub_ops_t *ops;  /**< Active VTable implementation (DDS backend) */
    void *backend_ctx;         /**< Backend-specific private context pointer */

    uv_loop_t *loop;
    shm_ring_t ring;
    struct net_buf_pool *io_pool;  // [Phase 4] 注入的 IO 内存池引用

    const edge_tag_meta_t *metadata_table;
    uint32_t metadata_count;

    // --- [Batch Wakeup] 优化 ---
    struct {
        edge_wakeup_fn wakeup;
        void *ctx;
    } listeners[16];
    uv_mutex_t listener_lock;   /**< Guards listeners[] and listener_count. */
    bool listener_lock_inited;
    atomic_int listener_count;
    uv_check_t batch_check;     /**< [新增] 用于在本轮 Loop 结束前合并通知 */
    atomic_bool batch_pending;  /**< [新增] 标记是否有待处理的批次 */

    datahub_ref_t refs[32];  // [新增] 引用注册表，支持32个并发大块数据流
    atomic_int ref_count;    // [优化] 改为原子类型

    _Atomic(datahub_on_data_cb) legacy_cb;
    _Atomic(void *) legacy_user_data;
    uv_async_t legacy_async;

    // --- [ADR-0001] Metrics ---
    uv_timer_t metrics_timer;
    int metrics_active;
    metric_entry_t metrics[MAX_METRICS];
    uint32_t metric_count;

    // --- [ARCH-DEEP-01] Fine-Grained Subscription Engine ---
    datahub_subscriber_entry_t subscribers[DATAHUB_MAX_SUBSCRIBERS];
    uv_mutex_t sub_lock;
    bool sub_lock_inited;      /**< Only initialized hubs may destroy it. */
    bool legacy_async_inited;  /**< Only the ring path creates the async handle. */
    int next_sub_id;

    // --- [ADR-0005] Backend Stats Counters ---
    atomic_uint_fast64_t total_publishes;
    atomic_uint_fast64_t network_packets_tx;
    atomic_uint_fast64_t network_packets_rx;
    atomic_uint_fast64_t backend_drops;
};

#endif /* DATAHUB_PRIV_H */
