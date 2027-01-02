/**
 * @file stage_radar_tracker.c
 * @brief 雷达多目标追踪算子
 */

#include "stream_engine.h"
#include "radar_algo.h"
#include "edge_log.h"
#include <stdlib.h>
#include <string.h>

#define MAX_TRACKS 32
/* shortcut: 单帧点迹上限固定为 256，超出即丢弃该帧；生产端出现更大批次时，
 * 改成按批次容量分配缓冲。 */
#define MAX_DETECTIONS 256

typedef struct radar_tracker_ctx_s {
    radar_target_t tracks[MAX_TRACKS];
    bool det_associated[MAX_DETECTIONS];
    uint32_t output_tag;
    uint64_t last_ts;
} radar_tracker_ctx_t;

_Static_assert(sizeof(struct radar_tracker_ctx_s) <= sizeof(stage_radar_tracker_storage_t),
               "radar_tracker ctx exceeds stage storage");
/* Node at storage head, ctx immediately after the aligned node. */
#define RADAR_CTX_OFFSET \
    (((sizeof(pipeline_stage_t) + _Alignof(radar_tracker_ctx_t) - 1) / _Alignof(radar_tracker_ctx_t)) * \
     _Alignof(radar_tracker_ctx_t))
_Static_assert(RADAR_CTX_OFFSET + sizeof(radar_tracker_ctx_t) <=
                   sizeof(stage_radar_tracker_storage_t),
               "radar_tracker node + ctx exceeds stage_radar_tracker_storage_t");

static stage_ret_t _radar_tracker_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    radar_tracker_ctx_t *ctx = (radar_tracker_ctx_t *)stage->priv_state;

    // 期望输入是检测到的点迹 (x, y 数组对)
    if (ev->type != PIPEMSG_TYPE_BATCH) return STAGE_DROP;
    if (!ev->payload.batch.local || ev->payload.batch.local->count <= 0 ||
        !ev->payload.batch.local->values) return STAGE_ERROR;

    uint32_t out_cap = (uint32_t)ev->payload.batch.local->count;
    uint32_t det_count = out_cap / 2;
    double *det_x = (double *)ev->payload.batch.local->values;
    double *det_y = det_x + det_count;

    uint64_t now = ev->ts;
    double dt = 0.05;
    if (ctx->last_ts != 0) {
        dt = (now > ctx->last_ts) ? (double)(now - ctx->last_ts) / 1e9 : 0.0;
    }
    if (dt <= 0) dt = 0.05;
    ctx->last_ts = now;

    if (radar_tracker_update(ctx->tracks, MAX_TRACKS, det_x, det_y, det_count,
                             ctx->det_associated, MAX_DETECTIONS, dt) != 0) {
        LOG_WARN(LOG_CAT_CORE,
                 "Radar Tracker: frame rejected (%u detections, capacity %d)",
                 det_count, MAX_DETECTIONS);
        return STAGE_DROP;
    }

    // 构造输出：活跃的目标
    // 输出复用输入缓冲，容量只能由 count 推断，超出部分截断
    uint32_t active_count = 0;
    double *out_ptr = (double *)ev->payload.batch.local->values;

    for (int i = 0; i < MAX_TRACKS; i++) {
        if (!(ctx->tracks[i].active && ctx->tracks[i].hits >= 2)) continue;
        if ((active_count + 1) * 2 > out_cap) {
            LOG_WARN(LOG_CAT_CORE,
                     "Radar Tracker: output truncated to %u doubles", out_cap);
            break;
        }
        out_ptr[active_count * 2] = ctx->tracks[i].x;
        out_ptr[active_count * 2 + 1] = ctx->tracks[i].y;
        active_count++;
    }

    ev->payload.batch.local->count = (int)(active_count * 2);
    ev->tag_id = ctx->output_tag;

    return (active_count > 0) ? STAGE_OK : STAGE_DROP;
}

static pipeline_stage_t *_radar_tracker_build(stage_radar_tracker_storage_t *storage,
                                              uint32_t output_tag) {
    pipeline_stage_t *s;
    radar_tracker_ctx_t *ctx;
    if (storage) {
        uint8_t *base = storage->raw;
        s = (pipeline_stage_t *)(void *)base;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
        ctx = (radar_tracker_ctx_t *)(void *)(base + RADAR_CTX_OFFSET);
    } else {
        uint8_t *mem = calloc(1, RADAR_CTX_OFFSET + sizeof(radar_tracker_ctx_t));
        if (!mem) return NULL;
        s = (pipeline_stage_t *)(void *)mem;
        ctx = (radar_tracker_ctx_t *)(void *)(mem + RADAR_CTX_OFFSET);
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->output_tag = output_tag;

    strncpy(s->name, "RADAR_TRACKER", 31);
    s->process = _radar_tracker_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;

    LOG_INFO(LOG_CAT_CORE, "Radar Tracker Stage created (Max Tracks: %d)", MAX_TRACKS);
    return s;
}

pipeline_stage_t *stage_radar_tracker_create(uint32_t output_tag) {
    return _radar_tracker_build(NULL, output_tag);
}

pipeline_stage_t *stage_radar_tracker_create_in(stage_radar_tracker_storage_t *storage,
                                                uint32_t output_tag) {
    if (!storage) return NULL;
    return _radar_tracker_build(storage, output_tag);
}

pipeline_stage_t *stage_radar_tracker_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx) {
    (void)loader_ctx;
    return stage_radar_tracker_create((uint32_t)def->params.u1);
}
