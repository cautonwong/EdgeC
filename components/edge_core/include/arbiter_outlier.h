/**
 * @file arbiter_outlier.h
 * @brief ADR-0023 被动从站异常驱逐（Outlier Detection）纯逻辑。
 *
 * 按 (bus_id, slave_id) 维护定长记录：连续超时达阈值即驱逐跳过常规
 * 轮询，退避 min(base * eject_count, max)，到期放行 1 个探活帧
 * （半开），成功清零恢复。同一总线驱逐占比受 max_ejection_percent
 * 封顶，超限停止驱逐并返回总线级告警事件（总线物理故障而非单表损坏）。
 *
 * 纯计算、无 I/O、无动态分配，时间由调用方注入（单调毫秒），可独立
 * 单测。slave_id 为 0 表示广播/未知，不跟踪、不驱逐。
 */
#ifndef ARBITER_OUTLIER_H
#define ARBITER_OUTLIER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARBITER_OUTLIER_MAX_SLAVES 128u
#define ARBITER_OUTLIER_DEFAULT_THRESHOLD 3u
#define ARBITER_OUTLIER_DEFAULT_BASE_BACKOFF_MS 5000u
#define ARBITER_OUTLIER_DEFAULT_MAX_BACKOFF_MS 60000u
#define ARBITER_OUTLIER_DEFAULT_MAX_EJECTION_PERCENT 50u

typedef struct {
    uint32_t threshold;             /**< 连续超时驱逐阈值 */
    uint32_t base_backoff_ms;       /**< 首次驱逐退避基数 */
    uint32_t max_backoff_ms;        /**< 退避上限 */
    uint32_t max_ejection_percent;  /**< 单总线驱逐占比上限（1..100） */
} arbiter_outlier_config_t;

typedef struct {
    uint32_t slave_id;
    uint16_t bus_id;
    uint16_t consecutive_timeouts;
    uint32_t eject_count;
    uint64_t ejected_until_ms; /**< 0 = 未驱逐 */
    bool probe_inflight;       /**< 半开探活帧已放行、未结算 */
    bool used;
} arbiter_outlier_entry_t;

typedef struct {
    arbiter_outlier_config_t config;
    arbiter_outlier_entry_t entries[ARBITER_OUTLIER_MAX_SLAVES];
} arbiter_outlier_table_t;

typedef enum {
    ARBITER_OUTLIER_ADMIT = 0,        /**< 正常派发 */
    ARBITER_OUTLIER_ADMIT_PROBE = 1,  /**< 半开探活派发（每驱逐期仅 1 个） */
    ARBITER_OUTLIER_REJECT_EJECTED = 2 /**< 驱逐期内跳过，命令留在队列 */
} arbiter_outlier_admit_t;

typedef enum {
    ARBITER_OUTLIER_EVENT_NONE = 0,
    ARBITER_OUTLIER_EVENT_EJECTED = 1,
    ARBITER_OUTLIER_EVENT_RECOVERED = 2,
    /** 驱逐被 max_ejection_percent 护栏挡下：疑似总线级故障，需告警。 */
    ARBITER_OUTLIER_EVENT_BUS_ALARM = 3
} arbiter_outlier_event_t;

typedef enum {
    ARBITER_OUTLIER_RESULT_SUCCESS = 0,
    ARBITER_OUTLIER_RESULT_TIMEOUT = 1,
    ARBITER_OUTLIER_RESULT_OTHER_FAIL = 2
} arbiter_outlier_result_t;

/** 初始化为默认配置（threshold 3、5s×N 上限 60s、50% 护栏）。 */
void arbiter_outlier_init(arbiter_outlier_table_t *table);

/** 覆盖配置；字段为 0 时保留当前值，percent 钳制到 1..100。 */
void arbiter_outlier_configure(arbiter_outlier_table_t *table,
                               const arbiter_outlier_config_t *config);

/**
 * 派发前准入判定。未知从站在此登记（表满时不跟踪、照常放行）。
 * 驱逐到期且无探活在途时放行 1 个探活并标记在途，结算前其余命令
 * 继续被挡。*retry_at_ms（可为 NULL）在 REJECT 时给出最早可重试时刻。
 */
arbiter_outlier_admit_t arbiter_outlier_admit(arbiter_outlier_table_t *table, uint16_t bus_id,
                                              uint32_t slave_id, uint64_t now_ms,
                                              uint64_t *retry_at_ms);

/**
 * 结算一帧结果。成功清零连续超时与驱逐状态；超时累计，达阈值尝试
 * 驱逐（受护栏约束）；探活帧的任何失败都按递增退避重新驱逐
 * （同样受护栏约束，护栏挡下时保持半开待下一次探活）。
 * 非探活的 OTHER_FAIL 不计入连续超时（只有超时证明从站无应答）。
 */
arbiter_outlier_event_t arbiter_outlier_on_result(arbiter_outlier_table_t *table, uint16_t bus_id,
                                                  uint32_t slave_id,
                                                  arbiter_outlier_result_t result,
                                                  uint64_t now_ms);

/** 某总线已知从站数与当前驱逐数（诊断/告警上下文）。 */
void arbiter_outlier_bus_stats(const arbiter_outlier_table_t *table, uint16_t bus_id,
                               uint64_t now_ms, uint32_t *known_out, uint32_t *ejected_out);

#ifdef __cplusplus
}
#endif

#endif /* ARBITER_OUTLIER_H */
