/**
 * @file north_retry_budget.h
 * @brief ADR-0023 北向 Retry Budget、全抖动退避与 70% 流式带宽令牌桶。
 *
 * 纯计算、无 I/O，时间与随机数由调用方注入，可独立单测。
 * - Retry Budget：并发重试 ≤ max(min_concurrency, active * percent%)，
 *   默认 25% + 保底 10（Envoy Circuit Breaking Retry Budgets）。
 * - 全抖动指数退避：rand01 * min(cap, base * 2^attempt)。
 * - 流式带宽桶：链路字节率的 70% 配额，突发上限为 1 秒配额；
 *   链路率未配置（0）时不限速。
 */
#ifndef NORTH_RETRY_BUDGET_H
#define NORTH_RETRY_BUDGET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NORTH_RETRY_DEFAULT_PERCENT 25u
#define NORTH_RETRY_DEFAULT_MIN_CONCURRENCY 10u
#define NORTH_STREAM_DEFAULT_PERCENT 70u

typedef struct {
    uint32_t percent;         /**< 重试占活跃流量的百分比上限 */
    uint32_t min_concurrency; /**< 保底并发重试数 */
    uint32_t active;          /**< 活跃正常流量并发数（调用方维护） */
    uint32_t retry_inflight;  /**< 已取额度、未归还的重试数 */
} north_retry_budget_t;

/** 初始化为默认 25% + 保底 10，活跃与在途清零。 */
void north_retry_budget_init(north_retry_budget_t *budget);

/** 当前并发重试上限：max(min_concurrency, active * percent / 100)。 */
uint32_t north_retry_budget_limit(const north_retry_budget_t *budget);

/** 取一个重试额度；超限返回 false 不阻塞，调用方退避后再试。 */
bool north_retry_budget_try_acquire(north_retry_budget_t *budget);

/** 归还一个重试额度（下溢钳制为 0，重复归还不产生负额度）。 */
void north_retry_budget_release(north_retry_budget_t *budget);

/**
 * 全抖动指数退避毫秒：rand01（0..1，钳制）乘以
 * min(cap_ms, base_ms * 2^attempt)。base/cap 为 0 时返回 0。
 */
uint32_t north_retry_backoff_ms(uint32_t attempt, uint32_t base_ms, uint32_t cap_ms, double rand01);

typedef struct {
    uint64_t rate_bytes_per_sec; /**< 配额速率（链路率 * percent%）；0 = 不限速 */
    uint64_t burst_bytes;        /**< 突发上限（1 秒配额） */
    uint64_t tokens_bytes;       /**< 当前可用字节令牌 */
    uint64_t last_refill_ms;     /**< 上次补充的单调毫秒 */
} north_stream_bucket_t;

/**
 * 按链路字节率初始化满桶：配额 = link_bytes_per_sec * percent / 100
 * （percent 为 0 时用默认 70）。link 为 0 时不限速。
 */
void north_stream_bucket_init(north_stream_bucket_t *bucket, uint64_t link_bytes_per_sec,
                              uint32_t percent, uint64_t now_ms);

/**
 * 尝试消费 bytes 字节配额。额度足够返回 true 并扣减；不足返回 false
 * 且不扣减（不部分发送）。单帧大于突发上限时，满桶也放行一次并
 * 清空令牌，避免大帧永久饿死。不限速时恒 true。
 */
bool north_stream_bucket_try_consume(north_stream_bucket_t *bucket, size_t bytes, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* NORTH_RETRY_BUDGET_H */
