/**
 * @file sqlite_service_internal.h
 * @brief Private declarations shared by the split SQLite service translation units.
 */
#ifndef SQLITE_SERVICE_INTERNAL_H
#define SQLITE_SERVICE_INTERNAL_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <sqlite3.h>
#include <uv.h>

#include "sqlite_service.h"

// 数据库架构版本 (V24: ADR-0025 snf_quarantine 毒丸死信隔离)
#define EDGE_DB_SCHEMA_VERSION 24

typedef struct {
    PipeMsg *buffer;
    /** 每条记录在插入边界采样的墙钟 (epoch µs)；零分配路径没有这块内存，为 NULL。 */
    uint64_t *wall_ts_us;
    int count;
    int capacity;
} data_batch_t;

struct sqlite_svc_s {
    sqlite3 *db;
    sqlite3 *flush_db; /**< 仅刷新 worker 使用；:memory: 时复用 db */
    uv_loop_t *loop;
    sqlite_config_t config;
    data_batch_t *active_buf;
    data_batch_t *flush_buf;
    data_batch_t static_active_buf;
    data_batch_t static_flush_buf;
    uv_mutex_t buf_lock;
    uv_mutex_t shard_lock; /**< protects current_shard between flush worker and GC */
    uv_mutex_t gc_lock;    /**< serializes GC work across sync call and worker */
    uv_work_t work_req;
    uv_work_t gc_work_req;
    uv_timer_t flush_timer;
    uv_timer_t gc_timer; /**< [Phase 9] 存储审计定时器 */
    _Atomic uint64_t last_wall_us; /**< 本库最近一次写入的墙钟 (epoch µs) */
    
    // --- [Backpressure] 背压控制 ---
    atomic_bool is_busy;      /**< [新增] 标记后台线程是否正在忙于刷盘 */
    uint64_t total_dropped;   /**< [新增] 因背压丢弃的消息计数 */

    int is_flushing;
    int last_flush_rc; /**< 异步 worker 的最近结果；非 0 时保留批次重试 */
    bool gc_busy;
    int gc_result; /**< 异步 GC worker 的最近结果，仅在 loop 线程回调读取 */
    bool is_allocated;
    bool are_buffers_allocated;
    uint8_t *batch_block; /**< SERIES/SHARDING 的 PipeMsg+墙钟合并分配块 */
    char current_shard[64];
    bool crash_before_commit; /**< 测试注入：COMMIT 前自杀，验证事务整体回滚 */
    _Atomic int exec_in_flight; /**< sqlite_svc_exec threadpool 任务在途数；destroy 须等其归零 */
    atomic_bool destroying;     /**< destroy 已开始：拒绝新的 exec，避免排空后又入队 */
};

int edge_sqlite_migrate_schema(sqlite_svc_t *svc);
bool edge_sqlite_table_has_wall_us(sqlite3 *db, const char *table_name);

#endif
