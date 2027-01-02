/**
 * @file stage_vibration_features.c
 * @brief 工业级振动特征提取算子 (RMS, Kurtosis, Skewness)
 */

#include "stream_engine.h"
#include "stream_engine_priv.h"
#include "edge_log.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define VIBRA_DEFAULT_WINDOW 128

typedef struct {
    double *window;
    size_t window_size;
    size_t cursor;
    uint32_t output_tag_rms;
    uint32_t output_tag_kurt;
    uint32_t output_tag_skew;
} vibra_features_ctx_t;

_Static_assert(sizeof(vibra_features_ctx_t) <= 2048, "vibration ctx exceeds stage state storage");
/* Inline window sits in storage_state after vibra_features_ctx_t, aligned to
 * double. STAGE_VIBRATION_INLINE_MAX_WINDOW (stream_engine.h) must be exact:
 * (2048 - 40) / 8 = 251. */
#define VIBRA_INLINE_WINDOW_OFFSET \
    (((sizeof(vibra_features_ctx_t) + _Alignof(double) - 1) / _Alignof(double)) * _Alignof(double))
_Static_assert(VIBRA_INLINE_WINDOW_OFFSET +
                       (size_t)STAGE_VIBRATION_INLINE_MAX_WINDOW * sizeof(double) <= 2048,
               "vibration inline window exceeds stage state storage");
_Static_assert(VIBRA_INLINE_WINDOW_OFFSET +
                       ((size_t)STAGE_VIBRATION_INLINE_MAX_WINDOW + 1) * sizeof(double) > 2048,
               "vibration inline max window is not exact");

static void calc_stats(const double *data, size_t n, double *rms, double *kurt, double *skew) {
    *rms = 0.0;
    *kurt = 0.0;
    *skew = 0.0;
    if (n == 0) return;
    double sum = 0.0, sum_sq = 0.0;

    for (size_t i = 0; i < n; i++) {
        double v = data[i];
        sum += v;
        sum_sq += v * v;
    }

    double mean = sum / (double)n;
    double var = (sum_sq / (double)n) - (mean * mean);
    double std = sqrt(var > 0 ? var : 0.0);

    *rms = sqrt(sum_sq / (double)n);

    if (std > 1e-9) {
        double m3 = 0.0, m4 = 0.0;
        for (size_t i = 0; i < n; i++) {
            double diff = data[i] - mean;
            m3 += diff * diff * diff;
            m4 += diff * diff * diff * diff;
        }
        *skew = (m3 / (double)n) / (std * std * std);
        *kurt = (m4 / (double)n) / (std * std * std * std);
    } else {
        *skew = 0.0;
        *kurt = 0.0;
    }
}

static stage_ret_t _proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    vibra_features_ctx_t *ctx = (vibra_features_ctx_t *)stage->priv_state;
    if (ev->type == PIPEMSG_TYPE_SCALAR) {
        ctx->window[ctx->cursor++] = ev->payload.val.f;
        if (ctx->cursor >= ctx->window_size) {
            ctx->cursor = 0;
            double rms, kurt, skew;
            calc_stats(ctx->window, ctx->window_size, &rms, &kurt, &skew);

            pipe_msg_t m1, m2, m3;
            pipe_msg_init_scalar(&m1, ctx->output_tag_rms, rms, ev->ts);
            pipe_msg_init_scalar(&m2, ctx->output_tag_kurt, kurt, ev->ts);
            pipe_msg_init_scalar(&m3, ctx->output_tag_skew, skew, ev->ts);

            // 安全发布到 DataHub
            if (stage->pipeline && stage->pipeline->engine && stage->pipeline->engine->bus.publish) {
                stream_bus_publish(&stage->pipeline->engine->bus, &m1);
                stream_bus_publish(&stage->pipeline->engine->bus, &m2);
                stream_bus_publish(&stage->pipeline->engine->bus, &m3);
            }
        }
        return STAGE_DROP;
    }
    return STAGE_DROP;
}

static void _cleanup(void *priv) {
    vibra_features_ctx_t *ctx = (vibra_features_ctx_t *)priv;
    if (ctx && ctx->window) free(ctx->window);
}

static pipeline_stage_t *_vibra_build(pipeline_stage_storage_t *storage, size_t window_size,
                                      uint32_t rms_tag, uint32_t kurt_tag, uint32_t skew_tag) {
    size_t effective = window_size > 0 ? window_size : VIBRA_DEFAULT_WINDOW;
    /* Reject before touching caller storage so a failed create_in leaves it intact. */
    if (storage && effective > STAGE_VIBRATION_INLINE_MAX_WINDOW) return NULL;

    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }
    vibra_features_ctx_t *ctx = (vibra_features_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    ctx->window_size = effective;
    ctx->output_tag_rms = rms_tag;
    ctx->output_tag_kurt = kurt_tag;
    ctx->output_tag_skew = skew_tag;
    if (storage) {
        double *window = (double *)(void *)(s->storage_state + VIBRA_INLINE_WINDOW_OFFSET);
        memset(window, 0, effective * sizeof(double));
        ctx->window = window;
    } else {
        ctx->window = calloc(effective, sizeof(double));
        if (!ctx->window) {
            free(s);
            return NULL;
        }
        s->cleanup_state = _cleanup;
    }

    strncpy(s->name, "VIBRA_FEAT", 31);
    s->process = _proc;
    s->priv_state = ctx;
    return s;
}

pipeline_stage_t *stage_vibration_features_create(size_t window_size, uint32_t rms_tag,
                                                  uint32_t kurt_tag, uint32_t skew_tag) {
    return _vibra_build(NULL, window_size, rms_tag, kurt_tag, skew_tag);
}

pipeline_stage_t *stage_vibration_features_create_in(pipeline_stage_storage_t *storage,
                                                     size_t window_size, uint32_t rms_tag,
                                                     uint32_t kurt_tag, uint32_t skew_tag) {
    if (!storage) return NULL;
    return _vibra_build(storage, window_size, rms_tag, kurt_tag, skew_tag);
}

/* File-local prototypes. */
pipeline_stage_t *stage_vibration_features_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx);
pipeline_stage_t *stage_vibration_features_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx) {    (void)loader_ctx;
    return stage_vibration_features_create((size_t)def->params.f1, (uint32_t)def->params.u1, (uint32_t)def->params.u2, (uint32_t)def->params.u3);
}
