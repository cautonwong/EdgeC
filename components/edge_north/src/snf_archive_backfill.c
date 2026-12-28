/**
 * @file snf_archive_backfill.c
 * @brief ADR-0025 `_archive_backfill` 令牌桶实现。
 */
#include "snf_archive_backfill.h"

void snf_token_bucket_init(snf_token_bucket_t *bucket, uint32_t rate_per_sec, uint64_t now_ms) {
    if (!bucket) return;
    bucket->rate_per_sec = rate_per_sec ? rate_per_sec : 1;
    bucket->tokens_milli = bucket->rate_per_sec * 1000u;
    bucket->last_refill_ms = now_ms;
}

uint32_t snf_token_bucket_take(snf_token_bucket_t *bucket, uint32_t want, uint64_t now_ms) {
    if (!bucket || want == 0) return 0;
    if (bucket->rate_per_sec == 0) snf_token_bucket_init(bucket, 1, now_ms);

    if (now_ms > bucket->last_refill_ms) {
        uint64_t elapsed = now_ms - bucket->last_refill_ms;
        /* 每毫秒补充 rate_per_sec 个 milli-token；封顶突发上限。 */
        uint64_t add = elapsed * bucket->rate_per_sec;
        uint64_t cap = (uint64_t)bucket->rate_per_sec * 1000u;
        uint64_t tokens = (uint64_t)bucket->tokens_milli + add;
        bucket->tokens_milli = (uint32_t)(tokens > cap ? cap : tokens);
        bucket->last_refill_ms = now_ms;
    }

    uint32_t available = bucket->tokens_milli / 1000u;
    uint32_t grant = want < available ? want : available;
    bucket->tokens_milli -= grant * 1000u;
    return grant;
}
