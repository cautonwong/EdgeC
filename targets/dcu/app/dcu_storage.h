#ifndef DCU_STORAGE_H
#define DCU_STORAGE_H

#include <stdbool.h>
#include <stdint.h>
#include <uv.h>

/* Forward declarations for SQLite handle types */
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
typedef struct dcu_gc_job dcu_gc_job_t;

#define STORAGE_CACHE_MAX 128
#define STORAGE_ADDR_LEN 32

/**
 * @brief 实时最新数据缓存记录
 */
typedef struct {
    char meter_address[STORAGE_ADDR_LEN];
    uint32_t oad;
    double value;
    uint64_t ts;
    uint32_t device_id;  // [Added] 实例标识
} telemetry_cache_entry_t;

/**
 * @brief 电表历史断面冻结记录结构体 (供北向查询返回)
 */
typedef struct {
    char meter_address[STORAGE_ADDR_LEN];
    uint32_t freeze_oad;   // 冻结 OAD，如 OAD_DAILY_FREEZE (0x50040200)
    uint64_t freeze_time;  // 断面时间戳 (对应 OAD 20210200)
    uint32_t source_oad;   // 数据源 OAD，如 OAD_ACTIVE_ENERGY (0x00100200)
    double frozen_value;   // 快照值
} dcu_freeze_record_t;

/**
 * @brief 集中器生产级 SQLite 存储服务主体 (事务批量合并与 Flash 寿命保护)
 */
typedef struct {
    sqlite3* db;      // SQLite 3 数据库句柄
    uv_loop_t* loop;  // libuv 事件循环

    // 双缓冲队列与写入互斥锁
    telemetry_cache_entry_t cache[STORAGE_CACHE_MAX];
    uint16_t cache_count;
    uv_mutex_t lock;  // 线程安全锁

    uv_timer_t flush_timer;  // 10s 闲时合并批量写入刷盘定时器
    bool timer_active;

    uv_timer_t gc_timer;  // 每分钟保留期 + 容量回收
    bool gc_timer_active;
    uint32_t retention_days;  // 0 = keep forever
    uint32_t quota_mb;        // 0 = no quota

    dcu_gc_job_t* gc_job;  // 在途后台回收作业（堆分配，可脱离 storage）
    bool gc_in_flight;     // 防止并发 GC
    uv_mutex_t gc_lock;    // 串行化同步回收
    char* db_path;         // 独立连接复用的数据库路径

    sqlite3_stmt* stmt_freeze;  // [Optimization] 预编译的冻结写入语句，避免 6000 次高频释放
    sqlite3_stmt* stmt_trim_freeze;  // 预编译的冻结裁剪语句，避免逐点 prepare/finalize
} dcu_storage_t;

/* --- 生产级 API 函数原型声明 --- */

/**
 * @brief 初始化 SQLite 存储服务，加载建表 SQL 并开启 WAL 寿命优化模式
 */
int dcu_storage_init(dcu_storage_t* storage, uv_loop_t* loop, const char* db_path);

/**
 * @brief 设置历史表保留期与主库+WAL 容量上限；0 表示不启用对应限制。
 */
void dcu_storage_set_retention(dcu_storage_t* storage, uint32_t retention_days, uint32_t quota_mb);

/**
 * @brief 立即执行一次保留期 + 容量回收。
 *
 * 只删 telemetry 历史表，永不删 dcu_telemetry_latest（最新值快照）或参数/事件表；
 * 单表也至少保留 1 行。返回 1 有回收、0 无需回收、负值失败。
 */
int dcu_storage_gc(dcu_storage_t* storage);

/**
 * @brief 在 libuv 工作线程上异步执行一次回收（独立 SQLite 连接）。
 *
 * 返回 1 已排队、0 跳过（:memory:、无保留/容量限制或已有 GC 在途）、负值失败。
 * 仅在创建 storage 的 loop 线程调用。
 */
int dcu_storage_gc_async(dcu_storage_t* storage);

/**
 * @brief 写入实时遥测数据进入内存缓冲队列 (双缓冲 Flash 保护)
 */
int dcu_storage_write_telemetry(dcu_storage_t* storage, const char* addr, uint32_t device_id,
                                uint32_t oad, double value);

/**
 * @brief 直接写入历史断面日冻结/月冻结快照数据 (Class 9)
 */
int dcu_storage_write_freeze(dcu_storage_t* storage, const char* addr, uint32_t freeze_oad,
                             uint64_t freeze_time, uint32_t src_oad, double value);

/**
 * @brief 按 (meter, freeze_oad, src_oad) 只保留最新 keep 条；须在写入事务内调用
 */
int dcu_storage_trim_freeze(dcu_storage_t* storage, const char* addr, uint32_t freeze_oad,
                            uint32_t src_oad, uint32_t keep);

/**
 * @brief 写入 3xxx 异常事件记录 (Class 7)
 */
int dcu_storage_write_event(dcu_storage_t* storage, const char* addr, uint16_t oi,
                            uint64_t start_time, uint64_t end_time, float snapshot_val);

/**
 * @brief 强制强行刷盘：将内存缓冲区的所有数据在单个批量事务内落盘
 */
int dcu_storage_flush(dcu_storage_t* storage);

/**
 * @brief 核心物理查询：根据 RSD 时间区间与指定的 OAD，利用复合索引快速检索历史冻结断面 (Class 9)
 */
int dcu_storage_query_freeze(dcu_storage_t* storage, const char* addr, uint32_t freeze_oad,
                             uint64_t start_time, uint64_t end_time,
                             dcu_freeze_record_t* out_records, uint16_t max_records,
                             uint16_t* out_count);

int dcu_storage_count_freezes(dcu_storage_t* storage, uint16_t* out_count);

/**
 * @brief 保存一个 Class 8 参数值并写一条审计记录。
 *
 * 读取旧值、upsert 与审计插入在同一个 `BEGIN IMMEDIATE` 内；任何一步失败都
 * 回滚并返回负值，RAM 由调用方保持不变。4000 A2 走时钟端口，不经过这里。
 */
int dcu_storage_param_save(dcu_storage_t* storage, uint16_t oi, uint8_t attr, const uint8_t* buf,
                           size_t len, const char* source);

/**
 * @brief 读取一个 Class 8 参数值。
 *
 * 返回 0 且写入 `*len`；无该行返回 1；参数错误或值大于 `cap` 返回负值（不截断）。
 */
int dcu_storage_param_load(dcu_storage_t* storage, uint16_t oi, uint8_t attr, uint8_t* buf,
                           size_t cap, size_t* len);

/**
 * @brief 显式开启与提交事务 (用于批量操作加速)
 */
int dcu_storage_begin_trans(dcu_storage_t* storage);
int dcu_storage_commit_trans(dcu_storage_t* storage);
int dcu_storage_rollback_trans(dcu_storage_t* storage);

/**
 * @brief 销毁存储服务，干净释放互斥锁并关闭 SQLite 指针
 *
 * 在途异步 GC 作业标记为 cancel + detached：不推进 loop，worker 每块检查取消，
 * loop 回调只释放作业自身，不再访问 storage。
 */
void dcu_storage_destroy(dcu_storage_t* storage);

#endif  // DCU_STORAGE_H
