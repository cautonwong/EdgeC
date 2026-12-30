/**
 * @file iems_node.h
 * @brief IEMS Commercial Energy Storage Aggregate Root (No-Contract Architecture)
 */

#ifndef IEMS_NODE_H
#define IEMS_NODE_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uv.h>

#include "datahub.h"
#include "edge_composition_root.h"
#include "edge_latest_value_port.h"
#include "iems_bms_cluster_engine.h"
#include "iems_fire_safety_interlock.h"
#include "iems_microgrid_coordinator.h"
#include "iems_multi_pcs_dispatcher.h"
#include "iems_pcs_controller.h"
#include "iems_strategy_port.h"
#include "point_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iems_node_s iems_node_t;

/* Product handles [0, IEMS_APP_BASE) are the dense point slots; the reserved
 * 4096 app slots live in [IEMS_APP_BASE, IEMS_APP_BASE + IEMS_APP_SLOT_TOTAL). */
#define IEMS_APP_BASE 131072u
#define IEMS_APP_SLOT_TOTAL (16u * 256u)
#define IEMS_DATAHUB_CAPACITY (IEMS_APP_BASE + IEMS_APP_SLOT_TOTAL)

typedef struct {
    const char *product_name; /**< 产品标识，默认 "IEMS" */
    const char *db_path;      /**< 数据库文件路径 */
    const char *shm_name;     /**< 共享内存段标识 */
    const char *wal_path;     /**< point_store WAL path (NULL = none) */
    const char *snap_path;    /**< point_store snapshot path (NULL = none) */
    /* Caller-allocated latest-value backing; ownership transfers to the node. */
    point_store_t *point_store;
    point_slot_t *point_slots;
    uint32_t datahub_capacity;       /**< Deprecated capacity hint; store uses exact layout. */
    double max_pcs_power_kw;         /**< PCS 额定功率 (kW) */
    double transformer_capacity_kva; /**< 变压器额定容量 (kVA) */
    double demand_limit_kw;          /**< 需量控制上限 (kW) */
} iems_node_config_t;

/**
 * @brief 创建并组装 IEMS 聚合根
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[16384];
} iems_node_storage_t;

size_t iems_node_storage_size(const iems_node_config_t *cfg);

iems_node_t *iems_node_create_in(iems_node_storage_t *storage, uv_loop_t *loop,
                                 const iems_node_config_t *cfg);

/**
 * @brief 销毁 IEMS 聚合根并释放所有资源
 */
void iems_node_destroy(iems_node_t *node);

/**
 * @brief 启动 IEMS 节点与自律业务引擎
 */
int iems_node_start(iems_node_t *node);

/**
 * @brief 停止 IEMS 节点
 */
int iems_node_stop(iems_node_t *node);

/**
 * @brief 单步推进微网协调与控制决策周期
 */
int iems_node_step(iems_node_t *node);

/* --- 子聚合获取接口 (Domain Getters) --- */
iems_bms_cluster_engine_t *iems_node_get_bms(iems_node_t *node);
iems_pcs_controller_t *iems_node_get_pcs(iems_node_t *node);
iems_microgrid_coordinator_t *iems_node_get_coordinator(iems_node_t *node);
iems_fire_safety_interlock_t *iems_node_get_fire_safety(iems_node_t *node);
iems_multi_pcs_dispatcher_t *iems_node_get_pcs_dispatcher(iems_node_t *node);
datahub_t *iems_node_get_datahub(iems_node_t *node);

/** @brief Process-private latest-value store and its consumer port. */
point_store_t *iems_node_get_point_store(iems_node_t *node);

/** @brief Drain the point_store dirty bitmap into the injected WAL path. */
int iems_node_wal_tick(iems_node_t *node);
const edge_latest_value_port_t *iems_node_get_latest_value_port(iems_node_t *node);
edge_composition_container_t *iems_node_get_container(iems_node_t *node);

struct edge_api_s;
struct edge_api_s *iems_node_get_edge_api(iems_node_t *node);
void iems_node_set_edge_api(iems_node_t *node, struct edge_api_s *api);

/** @brief The A1 clamped site PCS rating (kW) the node actually dispatches with. */
double iems_node_max_pcs_power_kw(const iems_node_t *node);

/* --- 核心业务领域方法 (Domain Operations) --- */

/**
 * @brief 把 coordinator 的 PCS 充放包络镜像到 controller；超硬件显式夹并计数
 *
 * 启动时在 apply_power_envelope 之后调用；node 为 NULL 时无操作。
 */
void iems_node_sync_pcs_envelope(iems_node_t *node);

/**
 * @brief 调度充放电功率 (带消防联动闭锁、BMS热失控限功率与变流器多机分摊保护)
 *
 * @param node 聚合根句柄
 * @param target_kw 期望调度功率 (正放负充)
 * @param out_actual_kw 输出实际被约束裁决后的执行功率
 * @return 0 成功执行, <0 故障/闭锁拒绝
 */
int iems_node_dispatch_power(iems_node_t *node, double target_kw, double *out_actual_kw);

/**
 * @brief 紧急停机断开保护
 */
int iems_node_emergency_trip(iems_node_t *node, const char *reason);

/**
 * @brief 瞬时健康失效时的 SAFETY 零功率停机（可恢复、边沿锁存）
 *
 * 关闭写闸、把控制器有功/无功清零并经唯一 8005 sink 以 SAFETY 来源下发 0。
 * 与 emergency_trip 不同，不把消防/故障标志永久锁存：条件恢复后调用
 * iems_node_safety_zero_reset() 允许下一次故障再次下发。仅在下发成功
 * （rc==0）时锁存：无路由/写失败保持未锁存，下一拍继续重试，避免 SAFETY 0
 * 从未到达 PCS。重复调用在锁存期间不会每拍重发。影子模式下拒绝。
 */
int iems_node_safety_zero(iems_node_t *node, const char *reason);

/** @brief 健康恢复后解除 safety_zero 边沿锁存（不改写闸）。 */
void iems_node_safety_zero_reset(iems_node_t *node);

/** @brief 是否仍有新鲜、有限、有效的 BMS SOC 采样（先按当前时钟刷新）。 */
bool iems_node_bms_fresh(iems_node_t *node);

/**
 * @brief 更新单簇 BMS 遥测数据并触发系统聚合与不变量校验
 *
 * 只有 voltage_v/current_a/soc_pct/max_temp_c 四个输入是真实测量；
 * soh/单体电压极值/最低温度/dT/dt/绝缘电阻没有数据源，标记为未测量字段，
 * 不伪造假值参与告警。非有限输入按最高告警（L3）处理。
 */
int iems_node_update_bms_rack(iems_node_t *node, uint8_t rack_id, double voltage_v,
                              double current_a, double soc_pct, double max_temp_c);

/**
 * @brief 南向轮询采样的镜像写入口 (镜像聚合的唯一写路径)
 *
 * 不变量:sample_ts 是采样(读帧编码发出)时刻,单位与 pipe_msg_t.ts 相同(uv_hrtime 纳秒);
 * 比 (device_id, tag_id) 槽当前内容更旧的采样被丢弃,迟到的轮询结果不能覆盖更晚的
 * 控制写。device_id 是 inventory 的稠密身份(1..63),不是从站地址;0 表示 tag 级视图,
 * 只写 device 0 槽。
 *
 * 每笔采样先写 (device_id, tag_id) 槽(按设备守卫),再派生 device 0 的 tag 级视图
 * (按视图自己的 ts 守卫)。tag-only 读者(REST/app/UI/CLI)读视图,多机同 tag 互不覆盖。
 * 未采集过的槽读到 ts==0。
 * 调用方须在轮询回调里调用,热路径无堆分配。
 *
 * @param node 聚合根句柄
 * @param device_id 设备身份(inventory id),0 = tag 级视图
 * @param tag_id 采集点
 * @param value 采样值
 * @param sample_ts 采样时刻(请求编码发出时,不是结果到达时)
 * @return 0 成功(含旧采样被丢弃), <0 参数非法或镜像写入失败
 */
int iems_node_ingest_sample(iems_node_t *node, uint32_t device_id, uint32_t tag_id, double value,
                            uint64_t sample_ts);

/**
 * @brief IEMS 控制环路延迟预算与看门狗统计 (AEP-407)
 */
typedef struct {
    uint64_t last_cycle_us; /**< 最近单步决策与下发总耗时 (微秒) */
    uint64_t max_cycle_us;  /**< 历史最大决策耗时 (微秒) */
    uint64_t watchdog_budget_us; /**< 控制环路安全看门狗预算截止时间 (微秒，默认 10000us 即 10ms) */
    uint32_t watchdog_trips; /**< 超出预算触发降级/看门狗保护的次数 */
    bool watchdog_degraded;  /**< 当前是否处于超时降级保护状态 */
} iems_loop_watchdog_stats_t;

/**
 * @brief 配置控制环路看门狗预算与安全降级阈值
 */
int iems_node_set_watchdog_budget(iems_node_t *node, uint64_t budget_us);

/**
 * @brief 获取控制环路延迟统计与看门狗状态
 */
int iems_node_get_watchdog_stats(iems_node_t *node, iems_loop_watchdog_stats_t *out_stats);

/**
 * @brief 重置看门狗降级状态，恢复正常调度
 */
int iems_node_reset_watchdog_degrade(iems_node_t *node);

/* 执行完成状态（消费者定接口）：北向回执只关心成功/失败/超时三态。
 * 总线 cmd_status_t 到这三态的映射由执行适配器负责，聚合根与端口调用方不依赖总线错误码。 */
typedef enum {
    IEMS_WRITE_DONE_OK = 0,
    IEMS_WRITE_DONE_FAILED = 1,
    IEMS_WRITE_DONE_TIMEOUT = 2
} iems_write_done_status_t;

/* 影子模式拒绝下行控制写的 typed 返回码（失败关闭，调用方必须按 <0 失败处理）。
 * 取独立值：正常模式 BMS L3 闭锁也返回 -3，同码会让调用方无法区分两种拒绝。
 * 仅本产品内部 C 宏；调用方契约仍是 rc != 0（<0）即失败，无协议/线格式变化。 */
#define IEMS_WRITE_DENIED_SHADOW (-100)
/* c20 单一 writer 拒绝码。取独立值，调用方按 <0 失败处理。 */
#define IEMS_WRITE_DENIED_NOT_OWNER (-101)      /* auto 下 strategy 以外的 8005 来源 */
#define IEMS_WRITE_DENIED_WRITE_DISABLED (-102) /* write_enable=false（本切片默认） */
#define IEMS_WRITE_DENIED_STALE (-103)          /* 命令超过 ttl，保留上一条目标 */
#define IEMS_WRITE_DENIED_NO_ROUTE (-104)       /* 路由不完整，不猜地址 */
#define IEMS_WRITE_DENIED_DEADBAND (-105)       /* 死区内且未到心跳：丢弃，不写 */
#define IEMS_WRITE_DENIED_INVALID (-106)        /* NaN/Inf 或 P 位无效 */
#define IEMS_WRITE_DENIED_GROUP_RESULT (-107)   /* group_result != IEMS_STRAT_OK */
#define IEMS_WRITE_DENIED_WATCHDOG (-108)       /* 控制环路看门狗降级保护中 */
#define IEMS_WRITE_DENIED_FIRE (-109)           /* 消防联锁急停/二级告警/断路器分断 */

/* 完成回调可能在总线/IO 线程触发，实现方必须自己保证线程安全（北向用 uv_async 回投）。
 * on_done 为 NULL 时行为与旧接口一致：只提交，不要结果。 */
typedef void (*iems_write_done_fn)(void *user, iems_write_done_status_t status);

typedef struct {
    void *ctx;
    /* 影子模式由组合根注入：true 时聚合根与执行出口拒绝一切下行控制写，
     * 返回 IEMS_WRITE_DENIED_SHADOW；读、轮询、遥测不经过本端口。 */
    bool shadow_mode;
    int (*write_tag)(void *ctx, int bus_id, uint32_t slave_id, uint32_t tag_id, double value,
                     const char *proto, iems_write_done_fn on_done, void *on_done_user);
} iems_execution_port_t;

/**
 * @brief 注入执行类端口。端口只交给聚合根持有，组合根不直接调用原始写接口。
 */
int iems_node_set_execution_port(iems_node_t *node, iems_execution_port_t port);

/**
 * @brief 领域写入口：先过聚合根校验，再经执行端口下发。
 *
 * slave_id 是点位的物理设备地址，由调用方的轮询路由决定；聚合根不猜默认值。
 * device_id 是 inventory 身份（影子槽键），0 表示只写 tag 级视图。
 * on_done/on_done_user 可选。8005 走 iems_node_apply_pcs_command（auto 下
 * operator/远程写计数拒绝，命令写口只归 strategy sink；SAFETY 急停旁路保留）。
 * 其余所有标签在进入 execution.write_tag 前统一经过边界守卫：isfinite、
 * write_enable、看门狗降级、消防联锁（急停/断路器分断/二级告警），拒绝码
 * 为 IEMS_WRITE_DENIED_INVALID / WRITE_DISABLED / WATCHDOG / FIRE。
 */
int iems_node_write_tag(iems_node_t *node, int bus_id, uint32_t slave_id, uint32_t device_id,
                        uint32_t tag_id, double value, const char *proto,
                        iems_write_done_fn on_done, void *on_done_user);

/**
 * @brief App-originated control write through the same safety gate.
 *
 * 8005 goes through dispatch_power (fire/watchdog/BMS/SOC/rating/shadow),
 * other tags through write_tag (shadow/finite/write_enable/watchdog/fire).
 */
int iems_node_submit_app_command(iems_node_t *node, int bus_id, uint32_t slave_id,
                                 uint32_t device_id, uint32_t tag_id, double value,
                                 const char *proto);

/* --- P5-03b c20: 8005 单一命令 sink (v3 auto 语义) --- */

/* 8005 命令来源。auto 模式（本切片唯一的模式；ControlMode/manual 尚未实现）
 * 只接受 STRATEGY，以及经 host ABI 授权/安全门控的 APP 命令；SAFETY 是既有
 * 紧急停机旁路；OPERATOR 是北向/远程/REST/CLI，auto 下拒绝并计数；ISLAND
 * 不是写者，本切片没有 island 状态输入，来源一律拒绝。 */
typedef enum {
    IEMS_PCS_SOURCE_STRATEGY = 0,
    IEMS_PCS_SOURCE_OPERATOR,
    IEMS_PCS_SOURCE_ISLAND,
    IEMS_PCS_SOURCE_SAFETY,
    IEMS_PCS_SOURCE_APP,
    IEMS_PCS_SOURCE_COUNT
} iems_pcs_command_source_t;

/* 命令记录（消费者定义）。seq/ts_ms/source 用于追踪唯一 producer；p_kw 正放负充，
 * 单位 kW；q_kvar 单位 kvar，符号沿用 PF 的 GRID_REACTIVE_POWER 坐标（不反转）。
 * valid_mask 必须至少置 P 或 Q 位；Q-only 命令只更新 PCS 控制器的无功设定，
 * 不写 8005。group_result 是产生该拍的上游 group 结果，
 * 非 IEMS_STRAT_OK 表示这不是一拍新决策，sink 不写并保留上一条有效目标。
 * ttl_ms 为 0 时用 IEMS_PCS_COMMAND_TTL_MS。 */
typedef struct {
    iems_pcs_command_source_t source;
    uint64_t seq;
    uint64_t ts_ms; /* 单调毫秒，命令决策时刻 */
    double p_kw;
    double q_kvar;
    uint32_t valid_mask;
    uint32_t ttl_ms;
    iems_strategy_result_t group_result;
} iems_pcs_command_t;

#define IEMS_PCS_COMMAND_VALID_P (1u << 0)
#define IEMS_PCS_COMMAND_VALID_Q (1u << 1)
#define IEMS_PCS_COMMAND_TTL_MS 3000u
#define IEMS_PCS_COMMAND_DEADBAND_KW 0.5
#define IEMS_PCS_COMMAND_HEARTBEAT_MS 1000u

/* 每源 accepted/rejected/dropped 与 winner 追踪 (source/seq/ts)。 */
#define IEMS_PCS_VERIFY_EVENT_NONE 0u
#define IEMS_PCS_VERIFY_EVENT_OK 1u
#define IEMS_PCS_VERIFY_EVENT_FAILED 2u
#define IEMS_PCS_VERIFY_EVENT_TIMEOUT 3u

typedef struct {
    uint64_t accepted;
    uint64_t rejected;
    uint64_t dropped;
} iems_pcs_source_stats_t;

typedef struct {
    iems_pcs_source_stats_t by_source[IEMS_PCS_SOURCE_COUNT];
    uint64_t execution_errors;
    uint32_t last_source;
    uint64_t last_seq;
    uint64_t last_ts_ms;
    double last_applied_kw;
    uint64_t last_apply_ms;
    /* W2-03: the execution port's completion callback, not the submit rc.
     * accepted above means "submit accepted"; only these counters report that
     * the driver response was verified (CMD_STATUS_SUCCESS) or not. */
    uint64_t verified_ok;
    uint64_t verified_failed;
    uint64_t verified_timeout;
    double last_verified_kw;
    uint64_t last_verified_ts_ms;
    /* Timestamps of the most recent failed/timeout completion, so the PCS
     * status port can tell whether a failure is newer than the last verified
     * response instead of treating the counters as permanent faults. */
    uint64_t last_failed_ts_ms;
    uint64_t last_timeout_ts_ms;
    /* Kind of the most recent completion event, to order same-millisecond
     * failure/success pairs. */
    uint32_t last_verify_event;
} iems_pcs_command_stats_t;

/**
 * @brief 8005 的唯一命令入口：P 位过来源/模式/新鲜度/死区门，再走 dispatch
 *        安全梯，对执行端口做一次写，dispatch 对 DataHub 做一次 shadow publish；
 *        Q 位只把 kvar 设定应用到 PCS 控制器，不写 8005。
 *
 * route (bus/slave/proto) 由调用方从 DB 轮询路由解析后传入（北向适配器同一模式）；
 * 不完整路由拒绝，不猜地址。write_enable 默认 false：本切片只建 sink 与守卫，
 * 不打开执行写。shadow 模式先拒绝，8005 字节不变、零 execution 调用、控制器
 * Q 不变。
 * @return 0 接受并应用；<0 拒绝/丢弃码见 IEMS_WRITE_DENIED_*，或 dispatch 安全梯码。
 */
int iems_node_apply_pcs_command(iems_node_t *node, const iems_pcs_command_t *cmd, int bus_id,
                                uint32_t slave_id, const char *proto);

/* 执行写总开关。默认 false；只有 schema-validated 站点配置 + 看门狗/消防健康时
 * 组合根才打开（W2-03）。 */
int iems_node_set_write_enable(iems_node_t *node, bool enable);
bool iems_node_write_enabled(const iems_node_t *node);
/* Shadow/old capability state: control writes are denied. */
bool iems_node_shadow_mode(const iems_node_t *node);

/* W2-03: the one resolved route for the mandatory safety stop. Injected by the
 * composition root from poll_tasks/inventory; without it emergency_trip
 * refuses to guess a slave address. */
int iems_node_set_safety_route(iems_node_t *node, int bus_id, uint32_t slave_id, const char *proto);

/* 快照每源计数与最近一次 winner。 */
int iems_node_get_pcs_command_stats(iems_node_t *node, iems_pcs_command_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif  // IEMS_NODE_H
