#ifndef SQLITE_SERVICE_H
#define SQLITE_SERVICE_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct uv_loop_s uv_loop_t;

#include "pipe_msg.h"  // For PipeMsg
#include "contract_data_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Schema version this binary migrates to; backup restore refuses newer bundles. */
int sqlite_service_schema_version(void);

// 存储策略定义
typedef enum {
    STRATEGY_LITE = 1,         // 覆盖写，省空间
    STRATEGY_SERIES = 2,       // 时序存储，异步批量
    STRATEGY_SHARDING = 3,     // 自动分表
    STRATEGY_TRANSACTION = 4,  // 强一致性事务
} storage_strategy_t;

// 存储服务上下文 (不透明句柄)
typedef struct sqlite_svc_s sqlite_svc_t;

// 错误回调
typedef void (*sqlite_err_cb)(int code, const char *msg);

// 存储服务配置
typedef struct {
    storage_strategy_t strategy;
    const char *db_path;
    int batch_size;
    int flush_interval_ms;
    int cache_size_kb;
    uint32_t max_db_size_mb; /**< [Phase 9] 数据库最大容量 (MB)，超过则触发自动清理 */
} sqlite_config_t;

/**
 * @brief [Issue #366] 调用方分配的 SQLite 服务预分配内存结构
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[1024];
} sqlite_svc_storage_t;

// --- API ---

/** sqlite_svc_create_ex 错误码：库版本高于程序支持的版本，拒绝启动。 */
#define SQLITE_SVC_ERR_SCHEMA_TOO_NEW (-2)

// 创建并初始化服务 (包含自动迁移、Pragma 调优)
sqlite_svc_t *sqlite_svc_create(uv_loop_t *loop, sqlite_config_t *cfg);

/**
 * @brief 同 sqlite_svc_create，并返回失败原因
 * @param out_error 成功为 0；库版本过新为 SQLITE_SVC_ERR_SCHEMA_TOO_NEW；其余失败为 -1
 */
sqlite_svc_t *sqlite_svc_create_ex(uv_loop_t *loop, sqlite_config_t *cfg, int *out_error);

/**
 * @brief [Issue #366] 在调用方预分配内存中创建 SQLite 服务 (Zero-Alloc)
 * @param storage 预分配的服务上下文内存
 * @param loop 事件循环
 * @param cfg 配置
 * @param active_buf_mem 调用方预分配的活跃批处理缓冲区 (可选，NULL 则动态分配)
 * @param active_capacity 活跃缓冲区容量
 * @param flush_buf_mem 调用方预分配的刷盘批处理缓冲区 (可选，NULL 则动态分配)
 * @param flush_capacity 刷盘缓冲区容量
 */
sqlite_svc_t *sqlite_svc_create_in(sqlite_svc_storage_t *storage, uv_loop_t *loop, sqlite_config_t *cfg,
                                   PipeMsg *active_buf_mem, int active_capacity,
                                   PipeMsg *flush_buf_mem, int flush_capacity);

/**
 * @brief [Nexus] 从契约初始化数据库 (自动建表、注入初始配置)
 * @param svc 数据库服务实例
 * @param contract 契约句柄
 */
int sqlite_svc_init_from_contract(sqlite_svc_t *svc, const edge_contract_t *contract);

// 插入数据 (内部根据策略自动路由)。墙钟 = 调用时刻 (epoch µs)，严格递增钳制。
int sqlite_svc_insert(sqlite_svc_t *svc, const PipeMsg *msg);

/**
 * @brief 用调用方在边界采样的墙钟插入一条记录。
 *
 * @param wall_ts_us 记录墙钟，epoch 微秒 (CLOCK_REALTIME)。telemetry 的主键是
 *                   (wall_ts_us, tag_id)；同一微秒同一 tag_id 会覆盖，调用方
 *                   负责按需钳制（SnF 的 buffer_data 会严格递增）。
 *
 * 仅 owning 构造器（sqlite_svc_create/_ex）可用；零分配 sqlite_svc_create_in 的
 * SERIES/SHARDING 路径没有逐条墙钟存储，本函数返回 -1 并记日志。零分配路径请用
 * sqlite_svc_insert()，其墙钟按 flush 时刻采样。
 */
int sqlite_svc_insert_at(sqlite_svc_t *svc, const PipeMsg *msg, uint64_t wall_ts_us);

// 同步刷盘（将内存批处理缓冲区立即写入 SQLite 数据库）
int sqlite_svc_flush_sync(sqlite_svc_t *svc);

/**
 * @brief 立即同步执行一次容量回收（定时器走 sqlite_svc_gc_async 线程池路径）。
 *
 * 以主库 + `-wal` 的总字节数对照 config.max_db_size_mb。分表策略只在存在
 * 多于一张分表且不删除 current_shard 时才 DROP 最旧表；单表策略按最旧 10%
 * 删除（至少保留 1 行）。返回 1 有回收、0 无需回收、负值失败。
 */
int sqlite_svc_gc_now(sqlite_svc_t *svc);

/**
 * @brief 在 libuv 线程池异步执行一次容量回收（定时器走此路径）。
 *
 * 返回 0 表示已排队或无需执行；-1 表示排队失败。数据库生命周期内完成，
 * destroy 会等待在途 worker 后再释放。
 */
int sqlite_svc_gc_async(sqlite_svc_t *svc);

// 查询回调定义
typedef int (*sqlite_svc_query_cb)(void *user_data, PipeMsg *msg);

/**
 * @brief 查询历史数据
 * @param start_ts 起始时间戳 (ms)
 * @param end_ts 结束时间戳 (ms)
 * @param cb 每行数据的回调
 * @param user_data 回调透传参数
 */
int sqlite_svc_query(sqlite_svc_t *svc, uint64_t start_ts, uint64_t end_ts, sqlite_svc_query_cb cb,
                     void *user_data);

// 同步冲刷内存缓冲至数据库
int sqlite_svc_flush(sqlite_svc_t *svc);

// 事务控制 (事务策略专用)
int sqlite_svc_begin_trans(sqlite_svc_t *svc);
int sqlite_svc_commit_trans(sqlite_svc_t *svc);

// 通用 SQL 执行回调 (用于非时序数据，如配置参数)
typedef void (*sqlite_exec_cb)(void *user_data, int status, char **errmsg);

/**
 * @brief 异步执行通用 SQL (DDL/DML)
 * @param sql SQL 语句
 * @param cb 执行完成回调
 */
int sqlite_svc_exec(sqlite_svc_t *svc, const char *sql, sqlite_exec_cb cb, void *user_data);

// 销毁
void sqlite_svc_destroy(sqlite_svc_t *svc);

/**
 * @brief 设置产品/全局参数 (支持 BLOB)
 * @param product 产品名 (如 "IEMS")
 * @param tag_id 契约中定义的参数 TagID
 * @param val 参数值指针 (可以是 double*, int*, string 等)
 * @param len 数据长度
 */
int sqlite_svc_set_param(sqlite_svc_t *svc, const char *product, uint32_t tag_id, const void *val,
                         size_t len);

/**
 * @brief 获取产品/全局参数
 * @param buf 接收缓冲区
 * @param buflen 缓冲区大小
 * @return 实际读取的字节数，失败返回 -1
 */
int sqlite_svc_get_param(sqlite_svc_t *svc, const char *product, uint32_t tag_id, void *buf,
                         size_t buflen);

/**
 * @brief 获取原始 SQLite 句柄 (用于高级配置加载)
 */
void *sqlite_svc_get_db_handle(sqlite_svc_t *svc);

/** @brief Path this service was opened with; NULL for a NULL service. */
const char *sqlite_svc_db_path(const sqlite_svc_t *svc);

/**
 * @brief Arm/disarm the crash-before-COMMIT test seam on this service
 * instance (target config_load and crash tests only).
 */
void sqlite_svc_set_crash_before_commit(sqlite_svc_t *svc, bool enabled);

/** @brief True when the crash-injection seam is armed on this service. */
bool sqlite_svc_crash_before_commit(const sqlite_svc_t *svc);

#ifdef __cplusplus
}
#endif

#endif  // SQLITE_SERVICE_H
