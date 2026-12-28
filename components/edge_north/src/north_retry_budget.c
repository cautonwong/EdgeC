/**
 * @file north_retry_budget.c
 * @brief ADR-0023 北向 Retry Budget、全抖动退避与流式带宽桶实现。
 */
#include "north_retry_budget.h"

#include <string.h>

void north_retry_budget_init(north_retry_budget_t *budget) {
    if (!budget) return;
    memset(budget, 0, sizeof(*budget));
    budget->percent = NORTH_RETRY_DEFAULT_PERCENT;
    budget->min_concurrency = NORTH_RETRY_DEFAULT_MIN_CONCURRENCY;
}

uint32_t north_retry_budget_limit(const north_retry_budget_t *budget) {
    if (!budget) return 0;
    uint64_t scaled = (uint64_t)budget->active * budget->percent / 100u;
    uint64_t limit = scaled > budget->min_concurrency ? scaled : budget->min_concurrency;
    return limit > UINT32_MAX ? UINT32_MAX : (uint32_t)limit;
}

bool north_retry_budget_try_acquire(north_retry_budget_t *budget) {
    if (!budget) return false;
    if (budget->retry_inflight >= north_retry_budget_limit(budget)) return false;
    budget->retry_inflight++;
    return true;
}

void north_retry_budget_release(north_retry_budget_t *budget) {
    if (!budget || budget->retry_inflight == 0) return;
    budget->retry_inflight--;
}

uint32_t north_retry_backoff_ms(uint32_t attempt, uint32_t base_ms, uint32_t cap_ms,
                                double rand01) {
    if (base_ms == 0 || cap_ms == 0) return 0;
    uint64_t ceiling = base_ms;
    for (uint32_t i = 0; i < attempt && ceiling < cap_ms; i++) {
        ceiling *= 2u;
    }
    if (ceiling > cap_ms) ceiling = cap_ms;
    if (!(rand01 > 0.0)) return 0; /* 含 NaN */
    if (rand01 > 1.0) rand01 = 1.0;
    return (uint32_t)(rand01 * (double)ceiling);
}

void north_stream_bucket_init(north_stream_bucket_t *bucket, uint64_t link_bytes_per_sec,
                              uint32_t percent, uint64_t now_ms) {
    if (!bucket) return;
    memset(bucket, 0, sizeof(*bucket));
    if (percent == 0) percent = NORTH_STREAM_DEFAULT_PERCENT;
    if (percent > 100u) percent = 100u;
    bucket->rate_bytes_per_sec = link_bytes_per_sec * percent / 100u;
    bucket->burst_bytes = bucket->rate_bytes_per_sec;
    bucket->tokens_bytes = bucket->burst_bytes;
    bucket->last_refill_ms = now_ms;
}

bool north_stream_bucket_try_consume(north_stream_bucket_t *bucket, size_t bytes,
                                     uint64_t now_ms) {
    if (!bucket) return false;
    if (bucket->rate_bytes_per_sec == 0) return true; /* 未配置链路率：不限速 */
    if (now_ms > bucket->last_refill_ms) {
        uint64_t elapsed_ms = now_ms - bucket->last_refill_ms;
        /* 分段乘除避免 elapsed * rate 溢出：整秒部分 + 余数部分。 */
        uint64_t add = (elapsed_ms / 1000u) * bucket->rate_bytes_per_sec +
                       (elapsed_ms % 1000u) * bucket->rate_bytes_per_sec / 1000u;
        uint64_t tokens = bucket->tokens_bytes + add;
        if (tokens < bucket->tokens_bytes || tokens > bucket->burst_bytes) {
            tokens = bucket->burst_bytes;
        }
        bucket->tokens_bytes = tokens;
        bucket->last_refill_ms = now_ms;
    }
    if ((uint64_t)bytes <= bucket->tokens_bytes) {
        bucket->tokens_bytes -= (uint64_t)bytes;
        return true;
    }
    /* 单帧大于突发上限：满桶时放行一次并清空，避免大帧永久饿死。 */
    if ((uint64_t)bytes > bucket->burst_bytes && bucket->tokens_bytes >= bucket->burst_bytes) {
        bucket->tokens_bytes = 0;
        return true;
    }
    return false;
}
