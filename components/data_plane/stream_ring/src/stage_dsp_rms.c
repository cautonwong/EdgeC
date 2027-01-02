#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_log.h"
#include "stream_engine.h"
#include "stream_engine_priv.h"

typedef struct {
    uint32_t output_tag_id;
    double last_rms;
    uint64_t trace_counter;
} dsp_rms_ctx_t;

_Static_assert(sizeof(dsp_rms_ctx_t) <= 2048, "dsp_rms ctx exceeds stage state storage");

/**
 * @brief RMS (均方根) 算法算子
 * 处理 PIPEMSG_TYPE_REF 类型的高频波形数据
 */
static stage_ret_t _dsp_rms_proc(pipeline_stage_t *s, pipe_msg_t *msg) {
    dsp_rms_ctx_t *ctx = (dsp_rms_ctx_t *)s->priv_state;

    if (msg->type != PIPEMSG_TYPE_REF) {
        return STAGE_OK;  // 忽略非引用类型数据
    }

    printf("\033[33m[DSP-DEBUG] RMS Proc Triggered for Tag %u\033[0m\n", msg->tag_id);

    float *samples = (float *)msg->payload.ref.ptr;
    size_t byte_count = msg->payload.ref.len;
    size_t count = byte_count / sizeof(float);

    if (!samples || count == 0) return STAGE_DROP;

    // 算法核心：RMS = sqrt(sum(x^2) / N)
    double sum_sq = 0.0;
    for (size_t i = 0; i < count; i++) {
        float val = samples[i];
        sum_sq += (double)val * val;
    }

    double rms = sqrt(sum_sq / (double)count);
    ctx->last_rms = rms;

    // 将计算结果封装为新的消息，写回 DataHub 业务点位
    pipe_msg_t out_msg;
    pipe_msg_init_scalar(&out_msg, ctx->output_tag_id, rms, msg->ts);

    // [Trace] 高频算法日志（采样输出）
    if (++ctx->trace_counter % 50 == 0) {
        printf("\033[36m[DSP-RMS] Computed RMS from %zu samples: %.2f V\033[0m\n", count, rms);
    }

    stream_bus_publish(&s->pipeline->engine->bus, &out_msg);

    return STAGE_OK;
}

static pipeline_stage_t *_dsp_rms_build(pipeline_stage_storage_t *storage, uint32_t output_tag_id) {
    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }
    dsp_rms_ctx_t *ctx = (dsp_rms_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));
    ctx->output_tag_id = output_tag_id;

    strncpy(s->name, "dsp_rms", sizeof(s->name) - 1);
    s->name[sizeof(s->name) - 1] = '\0';
    s->process = _dsp_rms_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

pipeline_stage_t *stage_dsp_rms_create(uint32_t output_tag_id) {
    return _dsp_rms_build(NULL, output_tag_id);
}

pipeline_stage_t *stage_dsp_rms_create_in(pipeline_stage_storage_t *storage, uint32_t output_tag_id) {
    if (!storage) return NULL;
    return _dsp_rms_build(storage, output_tag_id);
}

pipeline_stage_t *stage_dsp_rms_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    return stage_dsp_rms_create((uint32_t)def->params.u1);
}
