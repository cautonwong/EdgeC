/**
 * @file snf_manager.c
 * @brief Store-and-Forward 管理器实现
 */

#include "snf_manager.h"
#include "edge_log.h"
#include "snf_archive_backfill.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <uv.h>

struct snf_manager_s {
    snf_config_t config;
    bool is_online;
    uv_timer_t sync_timer;
    bool is_syncing;
    bool is_caller_allocated;
    uint32_t batch_count; /* records published but not yet confirmed */
    uint64_t last_wall_us; /* 本实例最近一次入库的墙钟，用于严格递增钳制 */
    snf_token_bucket_t backfill_bucket; /* ADR-0025 _archive_backfill 限速 */

    /* 整批确认用的待标记主键。telemetry 是 WITHOUT ROWID 且
     * PRIMARY KEY(wall_ts_us, tag_id)，所以只能按 (wall_ts_us, tag_id) 对标记。
     * 定长内嵌，避免为核心路径引入动态内存。 */
    snf_record_t batch[SNF_MAX_BATCH];
};

_Static_assert(sizeof(struct snf_manager_s) <= sizeof(snf_manager_storage_t),
               "snf_manager_storage_t is too small for struct snf_manager_s");

typedef enum {
    SNF_CONFIRM_READY,
    SNF_CONFIRM_INFLIGHT,
    SNF_CONFIRM_FAILED,
} snf_confirm_state_t;

/* 跨线程确认判据（契约见 snf_manager.h）：先采样 pending，为 0 再采样 failures。
 * 传输层必须在递减 inflight 之前发布失败计数；这样 pending 读到 0 时，已经发生
 * 的失败一定在 failures 里可见。反过来采样会漏掉中间态，把失败行标成已送达。 */
static snf_confirm_state_t _sample_confirm_state(snf_manager_t *mgr) {
    uint32_t inflight =
        mgr->config.pending_fn ? mgr->config.pending_fn(mgr->config.user_data) : 0;
    if (inflight > 0) return SNF_CONFIRM_INFLIGHT;

    uint32_t failed =
        mgr->config.failures_fn ? mgr->config.failures_fn(mgr->config.user_data) : 0;
    if (failed > 0) {
        LOG_WARN(LOG_CAT_NB,
                 "SnF: %u async publish failure(s) — discard the batch and replay next cycle.",
                 failed);
        return SNF_CONFIRM_FAILED;
    }
    return SNF_CONFIRM_READY;
}

static void _on_sync_timer(uv_timer_t *handle) {
    snf_manager_t *mgr = (snf_manager_t *)handle->data;
    if (!mgr->is_online || mgr->is_syncing) return;

    mgr->is_syncing = true;
    const snf_store_port_t *store = mgr->config.store;
    if (!store || !store->read_unsynced) {
        mgr->is_syncing = false;
        return;
    }

    if (mgr->batch_count > 0) {
        switch (_sample_confirm_state(mgr)) {
        case SNF_CONFIRM_INFLIGHT:
            LOG_INFO(LOG_CAT_NB,
                     "SnF: batch still in flight — keep it, do not republish.");
            mgr->is_syncing = false;
            return;
        case SNF_CONFIRM_FAILED:
            mgr->batch_count = 0;
            mgr->is_syncing = false;
            return;
        case SNF_CONFIRM_READY:
            break;
        }
        if (store->mark_synced &&
            store->mark_synced(store->ctx, mgr->batch, mgr->batch_count) != 0) {
            LOG_ERROR(LOG_CAT_NB, "SnF: Failed to mark records synced; retry next cycle");
            mgr->is_syncing = false;
            return;
        }
        mgr->batch_count = 0;
        mgr->is_syncing = false;
        return;
    }

    int total = 0;
    if (store->count_unsynced && store->count_unsynced(store->ctx, &total) == 0 && total > 0) {
        LOG_INFO(LOG_CAT_NB, "SnF: Detected %d unsynced records.", total);
    }

    snf_record_t records[SNF_MAX_BATCH];
    uint32_t read_count = 0;
    if (store->read_unsynced(store->ctx, mgr->config.sync_batch_size, records, SNF_MAX_BATCH,
                             &read_count) != 0) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to read unsynced records");
        mgr->is_syncing = false;
        return;
    }

    uint32_t queued = 0;
    /* ADR-0025 毒丸嫌疑：一般失败先记嫌疑并继续发本批其余记录。周期结束
     * 时若至少一条成功（链路活着、失败是这条记录自己的问题），嫌疑才
     * 持久化计数，连续达 SNF_MAX_POISON_RETRIES 次迁入隔离区；整批全
     * 失败是链路故障，不计数、不隔离，断网不丢数据（既有语义）。 */
    snf_record_t suspects[SNF_MAX_BATCH];
    uint32_t suspect_count = 0;
    for (uint32_t i = 0; i < read_count; i++) {
        PipeMsg msg = {0};
        msg.ts = records[i].ts;
        msg.tag_id = records[i].tag_id;
        msg.payload.val.f = records[i].value;
        /* quality 在 PipeMsg 是 8 位；上溢会把坏质量绕回好质量，饱和到 255。 */
        msg.quality = (uint8_t)(records[i].quality > 255u ? 255u : records[i].quality);
        msg.type = PIPEMSG_TYPE_SCALAR;

        LOG_DEBUG(LOG_CAT_NB, "SnF: Syncing record Tag=%u wall_us=%llu mono_ts=%llu", msg.tag_id,
                  (unsigned long long)records[i].wall_ts_us, (unsigned long long)msg.ts);

        int publish_rc =
            mgr->config.publish_fn(mgr->config.user_data, &msg, records[i].wall_ts_us);
        if (publish_rc == 0) {
            if (queued < SNF_MAX_BATCH) mgr->batch[queued] = records[i];
            queued++;
            continue;
        }
        if (publish_rc == SNF_PUBLISH_ERR_PERMANENT && store->note_failure &&
            store->quarantine_move) {
            uint32_t fail_count = 0;
            store->note_failure(store->ctx, &records[i], publish_rc, &fail_count);
            if (store->quarantine_move(store->ctx, &records[i], fail_count, publish_rc,
                                       "permanent publish error") == 0) {
                LOG_WARN(LOG_CAT_NB,
                         "SnF: quarantined poison record Tag=%u wall_us=%llu "
                         "fail_count=%u err=%d",
                         msg.tag_id, (unsigned long long)records[i].wall_ts_us, fail_count,
                         publish_rc);
                continue;
            }
        }
        if (!store->note_failure || !store->quarantine_move) {
            /* 无隔离端口：旧语义整批停下等下一周期。 */
            LOG_WARN(LOG_CAT_NB, "SnF: Publish failed for Tag=%u TS=%llu", msg.tag_id,
                     (unsigned long long)msg.ts);
            break;
        }
        LOG_WARN(LOG_CAT_NB, "SnF: Publish failed for Tag=%u TS=%llu (poison suspect)",
                 msg.tag_id, (unsigned long long)msg.ts);
        if (suspect_count < SNF_MAX_BATCH) suspects[suspect_count++] = records[i];
    }

    if (queued > 0) {
        for (uint32_t i = 0; i < suspect_count; i++) {
            uint32_t fail_count = 0;
            if (store->note_failure(store->ctx, &suspects[i], -1, &fail_count) != 0) continue;
            if (fail_count >= SNF_MAX_POISON_RETRIES &&
                store->quarantine_move(store->ctx, &suspects[i], fail_count, -1,
                                       "poison: max retries exceeded") == 0) {
                LOG_WARN(LOG_CAT_NB,
                         "SnF: quarantined poison record Tag=%u wall_us=%llu "
                         "fail_count=%u",
                         suspects[i].tag_id, (unsigned long long)suspects[i].wall_ts_us,
                         fail_count);
            }
        }
    }

    if (queued == 0) {
        mgr->is_syncing = false;
        return;
    }

    mgr->batch_count = (queued < SNF_MAX_BATCH) ? queued : SNF_MAX_BATCH;
    /* Re-sample after publishing: pending_fn may only become non-zero once
     * the transport has accepted the queued frames. */
    switch (_sample_confirm_state(mgr)) {
    case SNF_CONFIRM_INFLIGHT:
        LOG_INFO(LOG_CAT_NB,
                 "SnF: %u record(s) enqueued, batch still in flight — confirm after ACK.",
                 queued);
        mgr->is_syncing = false;
        return;
    case SNF_CONFIRM_FAILED:
        mgr->batch_count = 0;
        mgr->is_syncing = false;
        return;
    case SNF_CONFIRM_READY:
        break;
    }

    if (store->mark_synced &&
        store->mark_synced(store->ctx, mgr->batch, mgr->batch_count) != 0) {
        LOG_ERROR(LOG_CAT_NB, "SnF: Failed to mark records synced; retry next cycle");
        mgr->is_syncing = false;
        return;
    }
    mgr->batch_count = 0;
    mgr->is_syncing = false;
}

snf_manager_t *snf_manager_create_in(snf_manager_storage_t *storage, const snf_config_t *cfg) {
    if (!storage || !cfg || !cfg->store || !cfg->loop || !cfg->publish_fn) return NULL;
    /* 只跟踪 pending、不跟踪 failures 会把异步失败当成送达；契约要求成对提供。 */
    if (cfg->pending_fn && !cfg->failures_fn) return NULL;

    memset(storage, 0, sizeof(*storage));
    snf_manager_t *mgr = (snf_manager_t *)storage;
    mgr->is_caller_allocated = true;
    mgr->config = *cfg;
    if (mgr->config.sync_batch_size == 0) mgr->config.sync_batch_size = SNF_MAX_BATCH;
    /* 批大小受定长确认缓冲约束：超了没法标记，只会每轮重复发送。 */
    if (mgr->config.sync_batch_size > SNF_MAX_BATCH) mgr->config.sync_batch_size = SNF_MAX_BATCH;
    if (mgr->config.sync_interval_ms == 0) mgr->config.sync_interval_ms = 5000;
    if (mgr->config.archive_backfill_per_sec == 0)
        mgr->config.archive_backfill_per_sec = SNF_ARCHIVE_BACKFILL_PER_SEC;
    {
        struct timespec now;
        uint64_t now_ms = 0;
        if (clock_gettime(CLOCK_MONOTONIC, &now) == 0)
            now_ms = (uint64_t)now.tv_sec * 1000ULL + (uint64_t)now.tv_nsec / 1000000ULL;
        snf_token_bucket_init(&mgr->backfill_bucket, mgr->config.archive_backfill_per_sec,
                              now_ms);
    }

    if (mgr->config.store->ensure_schema &&
        mgr->config.store->ensure_schema(mgr->config.store->ctx) != 0) {
        LOG_WARN(LOG_CAT_NB, "SnF: schema ensure failed; continuing with existing schema");
    }

    uv_timer_init(cfg->loop, &mgr->sync_timer);
    mgr->sync_timer.data = mgr;
    uv_timer_start(&mgr->sync_timer, _on_sync_timer, mgr->config.sync_interval_ms, mgr->config.sync_interval_ms);

    LOG_INFO(LOG_CAT_NB, "SnF: Manager initialized.");
    return mgr;
}

void snf_manager_set_online(snf_manager_t *mgr, bool online) {
    if (!mgr) return;
    if (mgr->is_online != online) {
        mgr->is_online = online;
        LOG_INFO(LOG_CAT_NB, "SnF: State changed to %s", online ? "ONLINE" : "OFFLINE");
        if (online) {
            // Immediate sync attempt
            uv_timer_again(&mgr->sync_timer);
        }
    }
}

int snf_manager_buffer_data(snf_manager_t *mgr, const PipeMsg *msg) {
    if (!mgr || !msg) return -1;
    const snf_store_port_t *store = mgr->config.store;
    if (!store || !store->insert) return -1;

    /* 持久化边界采样一次墙钟。同一微秒的突发按 +1 钳制，保证 (wall_ts_us, tag_id)
     * 主键不互相覆盖；偏差上限为突发条数微秒。 */
    struct timespec now;
    uint64_t wall_ts_us = mgr->last_wall_us + 1;
    if (clock_gettime(CLOCK_REALTIME, &now) == 0) {
        uint64_t sampled =
            (uint64_t)now.tv_sec * 1000000ULL + (uint64_t)now.tv_nsec / 1000ULL;
        if (sampled > mgr->last_wall_us) wall_ts_us = sampled;
    }
    mgr->last_wall_us = wall_ts_us;

    return store->insert(store->ctx, msg, wall_ts_us);
}

int snf_manager_archive_backfill(snf_manager_t *mgr, uint32_t max_records, uint32_t *out_moved) {
    if (!mgr || !out_moved) return -1;
    *out_moved = 0;
    const snf_store_port_t *store = mgr->config.store;
    if (!store || !store->quarantine_list || !store->quarantine_retry) return -1;
    if (max_records == 0) return 0;

    struct timespec now;
    uint64_t now_ms = 0;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0)
        now_ms = (uint64_t)now.tv_sec * 1000ULL + (uint64_t)now.tv_nsec / 1000000ULL;
    /* 独立路由 _archive_backfill 的令牌桶限速：不挤占实时通道。 */
    uint32_t grant = snf_token_bucket_take(&mgr->backfill_bucket, max_records, now_ms);
    if (grant == 0) return 0;

    uint32_t moved = 0;
    while (moved < grant) {
        snf_quarantine_record_t list[SNF_MAX_BATCH];
        uint32_t cap = grant - moved;
        if (cap > SNF_MAX_BATCH) cap = SNF_MAX_BATCH;
        uint32_t count = 0;
        if (store->quarantine_list(store->ctx, list, cap, &count) != 0) {
            /* Partial progress still counts: report what already moved. */
            *out_moved = moved;
            return -1;
        }
        if (count == 0) break;
        for (uint32_t i = 0; i < count; i++) {
            if (store->quarantine_retry(store->ctx, list[i].record.wall_ts_us,
                                        list[i].record.tag_id) != 0) {
                *out_moved = moved;
                return moved > 0 ? 0 : -1;
            }
            moved++;
        }
    }
    *out_moved = moved;
    if (moved > 0)
        LOG_INFO(LOG_CAT_NB, "SnF: %s moved %u quarantined record(s) back to queue",
                 SNF_ARCHIVE_BACKFILL_ROUTE, moved);
    return 0;
}

static void _on_snf_close(uv_handle_t *handle) {
    snf_manager_t *mgr = (snf_manager_t *)handle->data;
    if (mgr && !mgr->is_caller_allocated) free(mgr);
}

void snf_manager_destroy(snf_manager_t *mgr) {
    if (!mgr) return;
    uv_timer_stop(&mgr->sync_timer);
    if (!uv_is_closing((uv_handle_t *)&mgr->sync_timer)) {
        uv_close((uv_handle_t *)&mgr->sync_timer, _on_snf_close);
    } else {
        if (!mgr->is_caller_allocated) free(mgr);
    }
}
