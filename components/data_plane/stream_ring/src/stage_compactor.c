/**
 * @file stage_compactor.c
 * @brief 工业级载荷压缩算子 (Delta Encoding & Batching)
 */

#include "stream_engine.h"
#include "stream_engine_priv.h"
#include "edge_log.h"
#include <stdlib.h>
#include <string.h>

#define COMPACTOR_MAX_ELEMENTS 4096
#define COMPACTOR_DEFAULT_ELEMENTS 10

typedef struct {
    uint32_t target_tag;
    uint32_t max_elements;
    uint32_t element_count;
    double *buffer;
    double *out_buf;
    uint32_t output_tag;
} compactor_ctx_t;

_Static_assert(sizeof(compactor_ctx_t) <= 2048, "compactor ctx exceeds stage state storage");
/* Inline buffer + out_buf sit in storage_state after compactor_ctx_t, aligned
 * to double. STAGE_COMPACTOR_INLINE_MAX_ELEMENTS (stream_engine.h) must be the
 * exact capacity: 40-byte ctx leaves 2008 bytes -> floor(2008 / 16) = 125
 * elements for two double arrays. */
#define COMPACTOR_INLINE_BUF_OFFSET \
    (((sizeof(compactor_ctx_t) + _Alignof(double) - 1) / _Alignof(double)) * _Alignof(double))
_Static_assert(COMPACTOR_INLINE_BUF_OFFSET +
                      2 * (size_t)STAGE_COMPACTOR_INLINE_MAX_ELEMENTS * sizeof(double) <= 2048,
               "compactor inline buffers exceed stage state storage");
_Static_assert(COMPACTOR_INLINE_BUF_OFFSET +
                      2 * ((size_t)STAGE_COMPACTOR_INLINE_MAX_ELEMENTS + 1) * sizeof(double) > 2048,
               "compactor inline max elements is not exact");

static stage_ret_t _proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    compactor_ctx_t *ctx = (compactor_ctx_t *)stage->priv_state;
    if (!ctx) return STAGE_ERROR;

    if (ev->type == PIPEMSG_TYPE_SCALAR && ev->tag_id == ctx->target_tag) {
        ctx->buffer[ctx->element_count++] = ev->payload.val.f;

        if (ctx->element_count >= ctx->max_elements) {
            // BATCH 只在本次同步 push 内有效，复用 out_buf 不需要每批分配
            memcpy(ctx->out_buf, ctx->buffer, ctx->element_count * sizeof(double));
            local_batch_t batch_view = {
                .count = (int)ctx->element_count,
                .capacity = ctx->max_elements,
                .values = ctx->out_buf,
            };
            pipe_msg_t batch;
            pipe_msg_init_batch(&batch, ctx->output_tag, &batch_view, ev->ts);

            stream_engine_push(stage->pipeline->engine, &batch);
            ctx->element_count = 0;
            return STAGE_OK;
        }
        return STAGE_DROP; // Buffering
    }

    return STAGE_DROP;
}

static void _cleanup(void *priv) {
    compactor_ctx_t *ctx = (compactor_ctx_t *)priv;
    if (ctx) {
        free(ctx->buffer);
        free(ctx->out_buf);
    }
}

static pipeline_stage_t *_compactor_build(stream_engine_t *engine,
                                          pipeline_stage_storage_t *storage, uint32_t target_tag,
                                          uint32_t max_elements, uint32_t output_tag) {
    if (max_elements > COMPACTOR_MAX_ELEMENTS) {
        LOG_ERROR(LOG_CAT_CORE, "Compactor: max_elements %u exceeds %d", max_elements,
                  COMPACTOR_MAX_ELEMENTS);
        return NULL;
    }
    uint32_t effective = max_elements > 0 ? max_elements : COMPACTOR_DEFAULT_ELEMENTS;
    /* Reject before touching caller storage so a failed create_in leaves it intact. */
    if (storage && effective > STAGE_COMPACTOR_INLINE_MAX_ELEMENTS) return NULL;

    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = stream_stage_alloc_node(engine);
        if (!s) return NULL;
    }
    compactor_ctx_t *ctx = (compactor_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    ctx->target_tag = target_tag;
    ctx->max_elements = effective;
    ctx->output_tag = output_tag;
    if (storage) {
        double *buf = (double *)(void *)(s->storage_state + COMPACTOR_INLINE_BUF_OFFSET);
        memset(buf, 0, 2 * (size_t)effective * sizeof(double));
        ctx->buffer = buf;
        ctx->out_buf = buf + effective;
    } else {
        ctx->buffer = calloc(effective, sizeof(double));
        ctx->out_buf = calloc(effective, sizeof(double));
        if (!ctx->buffer || !ctx->out_buf) {
            free(ctx->buffer);
            free(ctx->out_buf);
            return NULL;
        }
        s->cleanup_state = _cleanup;
    }

    strncpy(s->name, "COMPACTOR", 31);
    s->process = _proc;
    s->priv_state = ctx;

    LOG_INFO(LOG_CAT_CORE, "Compactor Stage created for Tag %u (Limit: %u)", target_tag, ctx->max_elements);
    return s;
}

pipeline_stage_t *stage_compactor_create(stream_engine_t *engine, uint32_t target_tag,
                                         uint32_t max_elements, uint32_t output_tag) {
    return _compactor_build(engine, NULL, target_tag, max_elements, output_tag);
}

pipeline_stage_t *stage_compactor_create_in(pipeline_stage_storage_t *storage,
                                            uint32_t target_tag, uint32_t max_elements,
                                            uint32_t output_tag) {
    if (!storage) return NULL;
    return _compactor_build(NULL, storage, target_tag, max_elements, output_tag);
}

pipeline_stage_t *stage_compactor_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx) {
    // f1 = target_tag, f2 = max_elements, u1 = output_tag
    return stage_compactor_create(loader_ctx ? loader_ctx->engine : NULL,
                                  (uint32_t)def->params.f1, (uint32_t)def->params.f2,
                                  (uint32_t)def->params.u1);
}
