/**
 * @file stage_transfer_function.c
 * @brief 实时传递函数算子 (支持 S 域定义，自动双线性变换)
 */

#include "stream_engine.h"
#include "edge_dsp.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    dsp_iir_storage_t filter_store;
    dsp_iir_t *filter;
    double fs;
} transfer_fn_ctx_t;

_Static_assert(sizeof(transfer_fn_ctx_t) <= 2048, "transfer_fn ctx exceeds stage state storage");

static stage_ret_t _transfer_fn_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    transfer_fn_ctx_t *ctx = (transfer_fn_ctx_t *)stage->priv_state;
    if (!ctx || !ctx->filter || !ev) return STAGE_ERROR;

    ev->payload.val.f = dsp_iir_process(ctx->filter, ev->payload.val.f);
    return STAGE_OK;
}

static pipeline_stage_t *_transfer_fn_build(stream_engine_t *engine,
                                            pipeline_stage_storage_t *storage,
                                            const edge_stage_def_t *def) {
    if (!def) return NULL;
    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = stream_stage_alloc_node(engine);
        if (!s) return NULL;
    }
    transfer_fn_ctx_t *ctx = (transfer_fn_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    /* Validate before publishing name/process/priv_state: a rejected build
     * returns NULL with the storage node left zeroed, and releases the engine-
     * pooled node on the engine path. */
    double f1 = def->params.f1;
    double f2 = def->params.f2;
    double f3 = def->params.f3;
    if (!isfinite(f1) || !isfinite(f2) || !isfinite(f3)) {
        stream_stage_release_node(engine, s);
        return NULL;
    }
    double fs = f1 > 0.0 ? f1 : 1000.0;
    double s_num[2] = {f2, f3};
    double s_den[2] = {(double)def->params.u1, 1.0}; // a1 默认为 1.0 (标准化)
    if (!isfinite(s_num[0]) || !isfinite(s_num[1]) ||
        !isfinite(s_den[0]) || !isfinite(s_den[1])) {
        stream_stage_release_node(engine, s);
        return NULL;
    }

    double z_num[2], z_den[2];
    dsp_s2z_bilinear(fs, s_num, s_den, z_num, z_den);
    if (!isfinite(z_num[0]) || !isfinite(z_num[1]) ||
        !isfinite(z_den[0]) || !isfinite(z_den[1]) || z_den[0] == 0.0) {
        stream_stage_release_node(engine, s);
        return NULL;
    }

    // 创建 1 阶 IIR (由 S 域 [b0, b1]/[a0, 1] 生成)
    ctx->filter = dsp_iir_create_in(&ctx->filter_store, 1, z_num, z_den);
    if (!ctx->filter) {
        stream_stage_release_node(engine, s);
        return NULL;
    }
    ctx->fs = fs;

    snprintf(s->name, sizeof(s->name), "TF_S_to_Z");
    s->process = _transfer_fn_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

/**
 * @brief 算子工厂实现
 * 参数映射: f1=fs, f2=s_num_b0, f3=s_num_b1, u1=s_den_a0 (a1固定为1.0)
 * 或通过更复杂的配置注入。
 */
pipeline_stage_t *stage_transfer_fn_create(stream_engine_t *engine, const edge_stage_def_t *def) {
    return _transfer_fn_build(engine, NULL, def);
}

pipeline_stage_t *stage_transfer_fn_create_in(pipeline_stage_storage_t *storage,
                                              const edge_stage_def_t *def) {
    if (!storage) return NULL;
    return _transfer_fn_build(NULL, storage, def);
}
