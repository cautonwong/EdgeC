/**
 * @file stage_wavelet_anomaly.c
 * @brief 基于小波变换 (DWT Haar) 的信号异常检测算子
 */

#include "stream_engine.h"
#include "edge_dsp.h"
#include "edge_log.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define ALARM_EVENT_ID 0xE001
#define WAVELET_DEFAULT_SIZE 256

typedef struct {
    double *buffer;
    double *scratch;
    double *dwt_scratch;
    size_t size;
    size_t cursor;
    uint32_t level;
    double threshold;
    uint32_t alarm_tag;
    bool buffer_full;
} wavelet_st_t;

_Static_assert(sizeof(wavelet_st_t) <= 2048, "wavelet ctx exceeds stage state storage");
/* Inline buffer/scratch/dwt_scratch (3 arrays of `size` doubles) sit in
 * storage_state after wavelet_st_t, aligned to double. The exact bound is
 * STAGE_WAVELET_INLINE_MAX_SIZE (stream_engine.h): (2048 - 64) / (3 * 8) = 82. */
#define WAVELET_INLINE_BUF_OFFSET \
    (((sizeof(wavelet_st_t) + _Alignof(double) - 1) / _Alignof(double)) * _Alignof(double))
_Static_assert(WAVELET_INLINE_BUF_OFFSET +
                      3 * (size_t)STAGE_WAVELET_INLINE_MAX_SIZE * sizeof(double) <= 2048,
               "wavelet inline buffers exceed stage state storage");
_Static_assert(WAVELET_INLINE_BUF_OFFSET +
                      3 * ((size_t)STAGE_WAVELET_INLINE_MAX_SIZE + 1) * sizeof(double) > 2048,
               "wavelet inline max size is not exact");

/**
 * @brief 小波异常检测处理
 * 输入: 标量采样
 * 输出: 当检测到高频异常时发布事件
 */
static stage_ret_t _wavelet_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    wavelet_st_t *ctx = (wavelet_st_t *)stage->priv_state;
    if (!ctx || ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_ERROR;

    // 1. 累积缓存
    ctx->buffer[ctx->cursor++] = ev->payload.val.f;
    if (ctx->cursor >= ctx->size) {
        ctx->cursor = 0;
        ctx->buffer_full = true;
    }

    // 2. 当缓存写满一轮时进行分析 (滑动窗口分析)
    if (ctx->buffer_full && ctx->cursor % (ctx->size / 4) == 0) {
        // 复制一份数据，因为 DWT 是覆盖式的
        double *tmp = ctx->scratch;
        memcpy(tmp, ctx->buffer, ctx->size * sizeof(double));

        // 3. 执行 Haar 小波变换
        dsp_dwt_haar(tmp, ctx->size, ctx->level, ctx->dwt_scratch);

        // 4. 分析高频分量 (细节系数)
        // 对于 1 层分解，后一半 [n/2, n-1] 是细节系数
        double max_detail = 0;
        for (size_t i = ctx->size / 2; i < ctx->size; i++) {
            double val = fabs(tmp[i]);
            if (val > max_detail) max_detail = val;
        }


        // 5. 阈值判定
        if (max_detail > ctx->threshold) {
            LOG_WARN(LOG_CAT_CORE, "Wavelet Anomaly Detected! Max Detail: %.2f (Threshold: %.2f)",
                     max_detail, ctx->threshold);

            // 发布异常事件
            pipe_msg_t alarm;
            pipe_msg_init_event(&alarm, ALARM_EVENT_ID, (uint32_t)(max_detail * 100), ev->ts);
            alarm.tag_id = ctx->alarm_tag;

            // 直接将事件注入 DataHub (通过 StreamEngine 上下文通常更佳，但这里演示 Stage 返回)
            *ev = alarm;
            return STAGE_OK;
        }
    }

    return STAGE_DROP;
}

static void _wavelet_cleanup(void *priv) {
    wavelet_st_t *ctx = (wavelet_st_t *)priv;
    if (ctx && ctx->buffer) free(ctx->buffer);
}

static pipeline_stage_t *_wavelet_build(stream_engine_t *engine,
                                        pipeline_stage_storage_t *storage, uint32_t alarm_tag,
                                        double threshold, size_t size, uint32_t level) {
    size_t effective = size > 0 ? size : WAVELET_DEFAULT_SIZE;
    /* _wavelet_proc analyses every size/4 samples: size < 4 would divide by
     * zero there, so reject it on both paths instead of crashing in proc. */
    if (effective < 4) return NULL;
    /* Reject before touching caller storage so a failed create_in leaves it intact.
     * size == 0 defaults to 256, which exceeds STAGE_WAVELET_INLINE_MAX_SIZE. */
    if (storage && effective > STAGE_WAVELET_INLINE_MAX_SIZE) return NULL;

    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = stream_stage_alloc_node(engine);
        if (!s) return NULL;
    }
    wavelet_st_t *ctx = (wavelet_st_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    ctx->alarm_tag = alarm_tag;
    ctx->threshold = threshold > 0 ? threshold : 1.0;
    ctx->size = effective;
    ctx->level = level > 0 ? level : 1;
    if (storage) {
        double *mem = (double *)(void *)(s->storage_state + WAVELET_INLINE_BUF_OFFSET);
        memset(mem, 0, 3 * effective * sizeof(double));
        ctx->buffer = mem;
        ctx->scratch = mem + effective;
        ctx->dwt_scratch = mem + effective * 2;
    } else {
        double *mem = calloc(effective * 3, sizeof(double));
        if (!mem) return NULL;
        ctx->buffer = mem;
        ctx->scratch = mem + effective;
        ctx->dwt_scratch = mem + effective * 2;
        s->cleanup_state = _wavelet_cleanup;
    }

    strncpy(s->name, "WAVELET_ANOMALY", 31);
    s->process = _wavelet_proc;
    s->priv_state = ctx;
    return s;
}

/**
 * @brief 小波异常检测算子工厂
 * 参数: u1=alarm_tag, f1=threshold, f2=size(power of 2), f3=level
 */
pipeline_stage_t *stage_wavelet_anomaly_create(stream_engine_t *engine, uint32_t alarm_tag,
                                               double threshold, size_t size, uint32_t level) {
    return _wavelet_build(engine, NULL, alarm_tag, threshold, size, level);
}

pipeline_stage_t *stage_wavelet_anomaly_create_in(pipeline_stage_storage_t *storage,
                                                  uint32_t alarm_tag, double threshold,
                                                  size_t size, uint32_t level) {
    if (!storage) return NULL;
    return _wavelet_build(NULL, storage, alarm_tag, threshold, size, level);
}


/* File-local prototypes. */
pipeline_stage_t *stage_wavelet_anomaly_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_wavelet_anomaly_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    return stage_wavelet_anomaly_create(ctx ? ctx->engine : NULL, (uint32_t)def->params.u1,
                                       def->params.f1, (size_t)def->params.f2,
                                       (uint32_t)def->params.f3);
}
