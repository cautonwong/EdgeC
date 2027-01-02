#ifndef STREAM_ENGINE_H
#define STREAM_ENGINE_H

#include <stdint.h>
#include <stddef.h>
#include <stdalign.h>
#include <stdatomic.h>
#include "edge_loop.h"

#include "contract_data_types.h"
#include "pipe_msg.h"
#include "stream_bus_port.h"
#include "stream_sqlite_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct js_engine_s js_engine_t;
typedef struct battery_limit_s battery_limit_t;

/* In-process zero-copy batch payload. Only edge_stream pipeline stages read or
 * write it; the cross-process ring carries stream_event_t, which has no pointer
 * field. The type is named here (not in foundation) so a batch pointer cannot
 * be mistaken for a ring payload. */
typedef struct local_batch_s {
    int count;          /* <0 is malformed; stages reject it */
    uint32_t capacity;
    double *values;
} local_batch_t;

typedef struct {
    uint64_t (*get_monotonic_ms)(void);
    uint64_t (*get_calendar_ms)(void);
} engine_time_source_t;

typedef enum { 
    STAGE_OK = 0,      /**< 继续执行主分支 (next[0]) */
    STAGE_DROP = 1,    /**< 丢弃数据，终止当前流 */
    STAGE_ASYNC = 2,   /**< 异步挂起，等待 resume */
    STAGE_ERROR = -1,  /**< 逻辑错误，终止当前流 */
    
    // --- [Topology] 分支控制 ---
    STAGE_BRANCH_0 = 10, /**< 执行分支 0 */
    STAGE_BRANCH_1 = 11, /**< 执行分支 1 */
    STAGE_BRANCH_2 = 12, /**< 执行分支 2 */
    STAGE_BRANCH_3 = 13  /**< 执行分支 3 */
} stage_ret_t;

#define STAGE_NEXT(n) (STAGE_BRANCH_0 + (n))

// [新增] S17: Stage 健康状态
typedef enum {
    STAGE_HEALTH_GOOD = 0,
    STAGE_HEALTH_TIMEOUT = 1,    // 耗时过长
    STAGE_HEALTH_EXCEPTION = 2,  // 逻辑报错
    STAGE_HEALTH_DISABLED = 3    // 被手动禁用
} stage_health_t;

typedef struct pipeline_stage_s pipeline_stage_t;
typedef stage_ret_t (*stage_proc_fn)(pipeline_stage_t *stage, pipe_msg_t *ev);
typedef void (*stage_cleanup_fn)(void *priv_data);

/**
 * @brief [Checkpointing] 状态序列化回调
 * @param buf 输出缓冲区
 * @param max_len 缓冲区大小
 * @return 实际写入长度，失败返回 -1
 */
typedef int (*stage_save_state_fn)(pipeline_stage_t *stage, void *buf, size_t max_len);

/**
 * @brief [Checkpointing] 状态恢复回调
 */
typedef int (*stage_load_state_fn)(pipeline_stage_t *stage, const void *buf, size_t len);

struct pipeline_stage_s {
    char name[32];
    edge_loop_t *loop;              // Loop for scheduling async work
    struct pipeline_s *pipeline;  // Back-pointer to parent
    bool node_pooled;             /**< 来自静态池，加载器直接挂接，不按堆块释放 */
    stage_proc_fn process;
    void *priv_state;
    void *priv_cfg;
    stage_cleanup_fn cleanup_state;
    stage_cleanup_fn cleanup_cfg;

    // --- [Checkpointing] 状态持久化接口 ---
    stage_save_state_fn save_state;
    stage_load_state_fn load_state;

    // [新增] S17: 运行统计
    stage_health_t health;
    uint64_t last_proc_us;       /**< 上次处理耗时 (微秒) */
    uint64_t avg_proc_us;        /**< 平均处理耗时 (微秒) */
    uint64_t total_events;       /**< 处理总数 */
    uint64_t total_errors;       /**< 错误总数 */
    uint64_t circuit_breaker_us; /**< 触发熔断的阈值 (0 表示不熔断) */

    // --- [Topology] 拓扑连接 ---
    struct pipeline_stage_s *next[4]; /**< 支持最多 4 路分支输出 (next[0] 为默认主路) */

    // --- Zero-Alloc Inline Storage ---
    alignas(max_align_t) uint8_t storage_cfg[256];
    alignas(max_align_t) uint8_t storage_state[2048];
};

/**
 * @brief Caller-owned storage for one standard stage node (#412).
 *
 * Measured sizeof(struct pipeline_stage_s) == 2496 bytes (alignof 16) with
 * x86_64 gcc on 2027-01-01; rounded up to 3072 bytes (multiple of 16) to leave
 * headroom. The implementation must keep
 * `_Static_assert(sizeof(struct pipeline_stage_s) <= sizeof(pipeline_stage_storage_t))`.
 *
 * Ownership contract:
 *  - The caller owns the storage and it must outlive the stage's use in the
 *    pipeline (including any attached pipeline nodes).
 *  - The engine does not free this node: the node is marked node_pooled, so
 *    destroy/clear/replace only clear fields and never release() or free() it.
 *  - One storage must not back two live stages at the same time.
 *  - Before reusing the storage to construct another stage, detach the old
 *    node from its pipeline (e.g. stream_engine_clear_pipeline_stages).
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[3072];
} pipeline_stage_storage_t;

/**
 * @brief 线程安全/循环重用的 Stage 节点静态分配器 (Zero-Alloc)
 *
 * 从调用方引擎的 stage arena 分配；无空闲槽时返回 NULL（调用方必须
 * 检查），绝不覆盖仍在使用的槽。
 */
typedef struct stream_engine_s stream_engine_t;
pipeline_stage_t *stream_stage_alloc_node(stream_engine_t *engine);

typedef struct pipeline_s pipeline_t;

#define STREAM_ENGINE_MAX_STAGES 512

typedef struct {
    alignas(max_align_t) uint8_t raw[1400832];
} stream_engine_storage_t;

typedef struct dag_node_s {
    pipeline_stage_t *stage;
    atomic_int pending_inputs;
    uint32_t in_degree;
    uint32_t child_count;
    struct dag_node_s *children[8];
} dag_node_t;

typedef struct {
    uint32_t node_count;
    dag_node_t nodes[16];
    bool is_acyclic;
} dag_graph_t;

int dag_validate_acyclic(dag_graph_t *graph);
int dag_execute_parallel(stream_engine_t *engine, dag_graph_t *graph, pipe_msg_t *msg);

// [Consumer-Defined Control Interface] 解耦底层总线模块
typedef int (*stream_control_cb)(void *ctx, int bus_id, uint32_t tag_id, double value, const char *proto);
typedef struct {
    void *ctx;
    stream_control_cb submit_control;
} stream_control_ops_t;

// Consumer-defined configuration fallback. Products inject this at the composition
// root so the pipeline loader stays independent of edge_params/DataHub.
typedef struct {
    void *ctx;
    double (*get_double)(void *ctx, const char *key, double default_value);
} pipeline_config_port_t;

// pipeline_loader_ctx_t 的定义必须匹配 contract_data_types.h 中的前置声明
struct pipeline_loader_ctx_s {
    stream_sqlite_port_t db;
    pipeline_config_port_t config;
    js_engine_t *js_engine;
    stream_control_ops_t control_ops; /**< [IoC] 用于指令触发，消费者定义的接口 */
    const char *audit_secret;          /**< VPP 审计签名密钥，组合根注入 */
    bool production;                   /**< 是否生产环境，组合根注入 */
    struct stream_engine_s *engine;    /**< 装配该管线的引擎，由加载器注入 */
};

stream_engine_t *stream_engine_create_in(stream_engine_storage_t *storage,
                                         const stream_bus_port_t *bus,
                                         edge_loop_t *loop, void *orch,
                                         const edge_stage_factory_entry_t *registry);

void stream_engine_destroy(stream_engine_t *engine);

void stream_engine_start(stream_engine_t *engine);

pipeline_t *stream_engine_add_pipeline(stream_engine_t *engine, const char *id,
                                       uint32_t trigger_tag);
pipeline_stage_t *pipeline_add_stage(pipeline_t *p, const char *name, stage_proc_fn proc,
                                     void *priv_state, stage_cleanup_fn cleanup_state,
                                     void *priv_cfg, stage_cleanup_fn cleanup_cfg);
/** 挂接静态池节点；不复制字段，也不释放节点。 */
pipeline_stage_t *pipeline_add_stage_node(pipeline_t *p, pipeline_stage_t *s);

/**
 * @brief [DDD 聚合根安全封装] 清空指定管线的所有算子节点 (内部线程安全处理)
 */
int stream_engine_clear_pipeline_stages(stream_engine_t *engine, const char *pipeline_id);

/**
 * @brief [DDD 聚合根安全封装] 原子替换指定管线的算子节点为新算子
 */
int stream_engine_replace_pipeline_stage(stream_engine_t *engine,
                                         const char *pipeline_id,
                                         pipeline_stage_t *new_stage);

/**
 * @brief [DDD 聚合根安全封装] 设置管线的触发测点
 */
int stream_engine_set_pipeline_trigger(stream_engine_t *engine,
                                       const char *pipeline_id,
                                       uint32_t trigger_tag);

int stream_engine_load_config(stream_engine_t *engine, const char *json_path,
                              pipeline_loader_ctx_t *ctx);

/**
 * @brief 算子工厂函数原型 (支持根据节点参数动态构造算子)
 */
typedef pipeline_stage_t *(*stage_factory_create_fn)(const char *name,
                                                      void *config_json,
                                                      pipeline_loader_ctx_t *ctx);

/**
 * @brief 注册自定义算子工厂 (支持二开产品插件化算子扩展)
 */
int stream_engine_register_stage_factory(stream_engine_t *engine, const char *type_name,
                                         stage_factory_create_fn factory_fn);

/**
 * @brief 从声明式 YAML / JSON 文本直接装配流计算 DAG (包含无环拓扑检查与自动连线)
 */
int stream_engine_load_yaml_contract(stream_engine_t *engine,
                                     const char *yaml_content,
                                     pipeline_loader_ctx_t *ctx);

/**
 * @brief 从声明式 YAML / JSON 文件路径直接装配流计算 DAG
 */
int stream_engine_load_yaml_file(stream_engine_t *engine,
                                 const char *yaml_path,
                                 pipeline_loader_ctx_t *ctx);

/**
 * @brief 导出流处理引擎当前运行拓扑的 Graphviz DOT 结构 (用于前端可视化与拓扑审计)
 * @return 动态分配的 DOT 字符串 (调用方需 free)
 */
char *stream_engine_export_dot(stream_engine_t *engine);

/**
 * @brief [S17] 从注入的静态元数据装配逻辑管线
 */
int stream_engine_load_static_metadata(stream_engine_t *engine, const edge_pipeline_def_t *metadata,
                                       int count, pipeline_loader_ctx_t *ctx);

void stream_engine_push(stream_engine_t *engine, pipe_msg_t *msg);
char *stream_engine_dump_json(stream_engine_t *engine);

/**
 * @brief [SE-06] Resumes a suspended pipeline.
 * This is called by an asynchronous stage's callback when its long-running task is complete.
 * @param p The pipeline to resume.
 */
void stream_engine_resume(pipeline_t *p);

/**
 * @brief 获取流引擎的异步通知句柄
 */
edge_async_t *stream_engine_get_notify_handle(stream_engine_t *engine);

/**
 * @brief [S17] 获取指定算子的健康状态
 */
stage_health_t pipeline_stage_get_health(pipeline_stage_t *stage);

/** @brief 该算子所属的流引擎；未挂载时返回 NULL。 */
stream_engine_t *pipeline_stage_get_engine(const pipeline_stage_t *stage);

// --- Standard Stage Factories ---
pipeline_stage_t *stage_filter_create(stream_engine_t *engine, uint32_t tag_id);
pipeline_stage_t *stage_filter_range_create(stream_engine_t *engine, double min, double max);
pipeline_stage_t *stage_transform_create(stream_engine_t *engine, double alpha, double beta);
pipeline_stage_t *stage_ema_create(stream_engine_t *engine, double alpha);
pipeline_stage_t *stage_clamp_create(stream_engine_t *engine, double min, double max);
pipeline_stage_t *stage_peak_shaving_create(stream_engine_t *engine, double threshold_w,
                                            uint32_t ctrl_tag);
pipeline_stage_t *stage_accumulate_create(stream_engine_t *engine);
pipeline_stage_t *stage_periodic_freeze_create(stream_engine_t *engine, int kind);
pipeline_stage_t *stage_time_guard_create(stream_engine_t *engine);
pipeline_stage_t *stage_sqlite_sink_create(stream_engine_t *stream_engine,
                                           const stream_sqlite_port_t *db, const char *table);
pipeline_stage_t *stage_js_rule_create(stream_engine_t *stream_engine, js_engine_t *engine,
                                       const char *script_path, bool is_async);
pipeline_stage_t *stage_battery_guard_create(battery_limit_t *limits);
pipeline_stage_t *stage_reflex_logic_create(stream_engine_t *engine,
                                            stream_control_ops_t control_ops, uint32_t bus_id,
                                            const char *proto, uint32_t target_tag,
                                            double threshold, bool greater_than, double action_val);

// --- Sprint 3: 工业级算法库扩展 ---
pipeline_stage_t *stage_moving_average_create(stream_engine_t *engine, uint32_t window_size);
pipeline_stage_t *stage_rbe_create(stream_engine_t *engine, double threshold_pct);

// --- Caller-allocated standard stage constructors (#412) ---
// Each stage_X_create_in places one stage node in caller-owned storage without
// dynamic allocation (see pipeline_stage_storage_t ownership contract above).
// Passing storage == NULL returns NULL.
pipeline_stage_t *stage_filter_create_in(pipeline_stage_storage_t *storage, uint32_t tag_id);
pipeline_stage_t *stage_filter_range_create_in(pipeline_stage_storage_t *storage, double min, double max);
pipeline_stage_t *stage_transform_create_in(pipeline_stage_storage_t *storage, double alpha, double beta);
pipeline_stage_t *stage_ema_create_in(pipeline_stage_storage_t *storage, double alpha);
pipeline_stage_t *stage_clamp_create_in(pipeline_stage_storage_t *storage, double min, double max);
pipeline_stage_t *stage_peak_shaving_create_in(pipeline_stage_storage_t *storage, double threshold_w,
                                               uint32_t ctrl_tag);
pipeline_stage_t *stage_accumulate_create_in(pipeline_stage_storage_t *storage);
pipeline_stage_t *stage_periodic_freeze_create_in(pipeline_stage_storage_t *storage, int kind);
pipeline_stage_t *stage_time_guard_create_in(pipeline_stage_storage_t *storage);
pipeline_stage_t *stage_reflex_logic_create_in(pipeline_stage_storage_t *storage,
                                               stream_control_ops_t control_ops, uint32_t bus_id,
                                               const char *proto, uint32_t target_tag,
                                               double threshold, bool greater_than, double action_val);
pipeline_stage_t *stage_rbe_create_in(pipeline_stage_storage_t *storage, double threshold_pct);

// --- Caller-allocated algorithm stage constructors (#412) ---
// Same ownership contract as the block above: storage == NULL returns NULL and
// the node lives in storage with node_pooled = true (engine never frees it).
pipeline_stage_t *stage_advanced_pid_create_in(pipeline_stage_storage_t *storage, double kp,
                                               double ki, double kd, double setpoint,
                                               double out_min, double out_max, uint32_t out_tag);
pipeline_stage_t *stage_battery_guard_create_in(pipeline_stage_storage_t *storage,
                                                const battery_limit_t *limits);
pipeline_stage_t *stage_dsp_rms_create_in(pipeline_stage_storage_t *storage, uint32_t output_tag_id);
pipeline_stage_t *stage_energy_integrator_create_in(pipeline_stage_storage_t *storage,
                                                    uint32_t state_tag_id);
pipeline_stage_t *stage_foc_core_create_in(pipeline_stage_storage_t *storage, uint32_t output_tag,
                                           double v_dc, double dt, double kp_i, double ki_i);
pipeline_stage_t *stage_iir_filter_create_in(pipeline_stage_storage_t *storage, uint32_t order,
                                             const double *b, const double *a);
pipeline_stage_t *stage_kinematics_create_in(pipeline_stage_storage_t *storage, uint32_t output_tag,
                                             double l1, double l2);
// Max moving-average window that fits in storage_state after _ma_st_t:
// (2048 - aligned_offsetof(double)) / sizeof(double) = (2048 - 32) / 8 = 252.
// standard_stages.c _Static_asserts the aligned offset + 252 doubles fit.
#define STAGE_MOVING_AVERAGE_INLINE_MAX_WINDOW 252
pipeline_stage_t *stage_moving_average_create_in(pipeline_stage_storage_t *storage,
                                                 uint32_t window_size);
pipeline_stage_t *stage_notch_filter_create_in(pipeline_stage_storage_t *storage, double f0,
                                               double fs, double q_factor, uint32_t output_tag);
pipeline_stage_t *stage_transfer_fn_create_in(pipeline_stage_storage_t *storage,
                                              const edge_stage_def_t *def);

// --- Caller-allocated Batch 3 stage constructors (#412) ---
// Ownership follows pipeline_stage_storage_t: storage == NULL returns NULL (no
// allocation); callers own storage and must outlive the attached node; the node
// is node_pooled so the engine never frees it. Legacy X_create keeps its heap
// ownership semantics. Where a stage keeps a variable-length buffer in
// storage_state, the *_INLINE_MAX_* bound below is the exact capacity that fits;
// create_in rejects larger requests before touching caller storage.
//
// STAGE_COMPACTOR_INLINE_MAX_ELEMENTS: buffer + out_buf (2 arrays of doubles)
// fit in storage_state after compactor_ctx_t: (2048 - 40) / (2 * 8) = 125.
#define STAGE_COMPACTOR_INLINE_MAX_ELEMENTS 125
pipeline_stage_t *stage_compactor_create_in(pipeline_stage_storage_t *storage,
                                            uint32_t target_tag, uint32_t max_elements,
                                            uint32_t output_tag);
// STAGE_VIBRATION_INLINE_MAX_WINDOW: one double window after the ctx:
// (2048 - 40) / 8 = 251.
#define STAGE_VIBRATION_INLINE_MAX_WINDOW 251
pipeline_stage_t *stage_vibration_features_create_in(pipeline_stage_storage_t *storage,
                                                     size_t window_size, uint32_t rms_tag,
                                                     uint32_t kurt_tag, uint32_t skew_tag);
// STAGE_WAVELET_INLINE_MAX_SIZE: buffer + scratch + dwt_scratch (3 arrays of
// doubles) after wavelet_st_t: (2048 - 64) / (3 * 8) = 82.
// create_in rejects size == 0 too: legacy size 0 defaults to 256, which exceeds
// this caller-allocated capacity.
#define STAGE_WAVELET_INLINE_MAX_SIZE 82
pipeline_stage_t *stage_wavelet_anomaly_create_in(pipeline_stage_storage_t *storage,
                                                  uint32_t alarm_tag, double threshold,
                                                  size_t size, uint32_t level);
pipeline_stage_t *stage_sqlite_sink_create_in(pipeline_stage_storage_t *storage,
                                              const stream_sqlite_port_t *db,
                                              const char *table);
// js_rule keeps cleanup_cfg (frees the JSValue persistent state): clear/detach
// the stage from any pipeline before reusing storage so cleanup_cfg runs first.
// QuickJS itself may still allocate internally during script execution.
pipeline_stage_t *stage_js_rule_create_in(pipeline_stage_storage_t *storage,
                                          js_engine_t *engine, const char *script_path,
                                          bool is_async);
pipeline_stage_t *stage_ahrs_quaternion_create_in(pipeline_stage_storage_t *storage,
                                                  uint32_t gyro_tag, uint32_t output_tag);
pipeline_stage_t *stage_ekf_soc_create_in(pipeline_stage_storage_t *storage, uint32_t current_tag,
                                          uint32_t voltage_tag, uint32_t soc_out_tag);
pipeline_stage_t *stage_mpc_dispatcher_create_in(pipeline_stage_storage_t *storage,
                                                 uint32_t soc_tag, uint32_t out_pcs_tag,
                                                 double dt, double capacity_ah,
                                                 double target_soc);
pipeline_stage_t *stage_sensor_fusion_create_in(pipeline_stage_storage_t *storage,
                                                uint32_t imu_tag, uint32_t gps_tag,
                                                uint32_t out_tag);
// vpp_logger create_in copies secret into storage_cfg (max 255 bytes); longer
// secrets and missing secrets in production are rejected before touching
// storage. Legacy create keeps its borrowed-pointer semantics.
pipeline_stage_t *stage_vpp_logger_create_in(pipeline_stage_storage_t *storage, const char *secret,
                                             bool production);
// stage_radar_tracker_storage_t: measured 32-track ctx (32 * 184 B
// radar_target_t + 256 det_associated + tags/ts = 6160 B) follows the 2496 B
// node; 8704 B covers both with alignment headroom.
typedef struct {
    alignas(max_align_t) uint8_t raw[8704];
} stage_radar_tracker_storage_t;
pipeline_stage_t *stage_radar_tracker_create_in(stage_radar_tracker_storage_t *storage,
                                                uint32_t output_tag);

// --- Stage factories (declared so definitions and callers share one signature) ---
void stream_engine_register_sim_pipeline(stream_engine_t *engine, const stream_bus_port_t *bus, uint32_t trigger_tag, uint32_t target_tag);
pipeline_stage_t *stage_energy_integrator_create(uint32_t state_tag_id);
pipeline_stage_t *stage_energy_integrator_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_sqlite_sink_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
const edge_stage_factory_entry_t *edge_stage_factory_get_registry(void);
pipeline_stage_t *stage_advanced_pid_create(double kp, double ki, double kd, double setpoint, double out_min, double out_max, uint32_t out_tag);
pipeline_stage_t *stage_ahrs_quaternion_create(uint32_t gyro_tag, uint32_t output_tag);
pipeline_stage_t *stage_ahrs_quaternion_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_anomaly_baseline_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_compactor_create(stream_engine_t *engine, uint32_t target_tag,
                                         uint32_t max_elements, uint32_t output_tag);
pipeline_stage_t *stage_compactor_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_dsp_rms_create(uint32_t output_tag_id);
pipeline_stage_t *stage_dsp_rms_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_ekf_soc_create(uint32_t current_tag, uint32_t voltage_tag, uint32_t soc_out_tag);
pipeline_stage_t *stage_ekf_soc_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_foc_core_create(uint32_t output_tag, double v_dc, double dt, double kp_i, double ki_i);
pipeline_stage_t *stage_iir_filter_create(stream_engine_t *engine, uint32_t order, const double *b, const double *a);
pipeline_stage_t *stage_kinematics_create(uint32_t output_tag, double l1, double l2);
pipeline_stage_t *stage_kinematics_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_radar_tracker_create(uint32_t output_tag);
pipeline_stage_t *stage_radar_tracker_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_notch_filter_create(double f0, double fs, double q_factor, uint32_t output_tag);
pipeline_stage_t *stage_notch_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_mpc_dispatcher_create(uint32_t soc_tag, uint32_t out_pcs_tag, double dt, double capacity_ah, double target_soc);
pipeline_stage_t *stage_mpc_dispatch_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_sensor_fusion_create(uint32_t imu_tag, uint32_t gps_tag, uint32_t out_tag);
pipeline_stage_t *stage_sensor_fusion_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_transfer_fn_create(stream_engine_t *engine, const edge_stage_def_t *def);
pipeline_stage_t *stage_vibration_features_create(size_t window_size, uint32_t rms_tag, uint32_t kurt_tag, uint32_t skew_tag);
pipeline_stage_t *stage_vpp_logger_create(const char *secret, bool production);
pipeline_stage_t *stage_vpp_logger_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_wavelet_anomaly_create(stream_engine_t *engine, uint32_t alarm_tag,
                                               double threshold, size_t size, uint32_t level);

pipeline_stage_t *stage_aggregator_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_linear_system_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_tf_s2z_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
#ifdef __cplusplus
}
#endif

#endif
