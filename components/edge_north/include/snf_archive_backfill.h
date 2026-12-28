/**
 * @file snf_archive_backfill.h
 * @brief ADR-0025 `_archive_backfill` 限速通道的令牌桶。
 *
 * 隔离区重试/历史补发走独立路由并受此桶限速，不挤占实时遥测与遥控
 * 下行。纯计算、无 I/O，时间由调用方注入（单调毫秒），可独立单测。
 */
#ifndef SNF_ARCHIVE_BACKFILL_H
#define SNF_ARCHIVE_BACKFILL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t rate_per_sec;    /**< 每秒补充令牌数，也是突发上限 */
    uint32_t tokens_milli;    /**< 当前令牌（千分之一，避免浮点） */
    uint64_t last_refill_ms;  /**< 上次补充的单调毫秒 */
} snf_token_bucket_t;

/** 初始化为满桶。rate_per_sec 为 0 时按 1 处理（永不完全堵死）。 */
void snf_token_bucket_init(snf_token_bucket_t *bucket, uint32_t rate_per_sec, uint64_t now_ms);

/**
 * 按流逝时间补充后取走至多 want 个令牌，返回实际授予数（可为 0）。
 * 不阻塞：额度不足时少给，调用方下周期再来。
 */
uint32_t snf_token_bucket_take(snf_token_bucket_t *bucket, uint32_t want, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* SNF_ARCHIVE_BACKFILL_H */
