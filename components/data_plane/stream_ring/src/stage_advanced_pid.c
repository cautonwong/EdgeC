/**
 * @file stage_advanced_pid.c
 * @brief 高级 PID 控制算子 (支持抗积分饱和)
 */

#include "stream_engine.h"
#include "edge_control.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    pid_adv_t pid;
    uint32_t output_tag;
    uint64_t last_ts;
} advanced_pid_ctx_t;

_Static_assert(sizeof(advanced_pid_ctx_t) <= 2048, "advanced_pid ctx exceeds stage state storage");

static stage_ret_t _pid_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    advanced_pid_ctx_t *ctx = (advanced_pid_ctx_t *)stage->priv_state;
    if (!ctx || ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_ERROR;

    uint64_t now_ns = ev->ts;
    double dt = 0.0;
    if (ctx->last_ts != 0) {
        dt = (double)(now_ns - ctx->last_ts) / 1e9;  // ns -> s
    }
    ctx->last_ts = now_ns;

    // First sample doesn't have a valid dt, so we just set last_input and return 0 (or drop)
    if (dt <= 0.0) {
        ctx->pid.last_input = ev->payload.val.f;
        return STAGE_DROP;
    }

    double output = control_pid_compute(&ctx->pid, ev->payload.val.f, dt);

    ev->tag_id = ctx->output_tag;
    ev->payload.val.f = output;
    
    return STAGE_OK;
}

static pipeline_stage_t *_advanced_pid_build(pipeline_stage_storage_t *storage, double kp,
                                             double ki, double kd, double setpoint,
                                             double out_min, double out_max, uint32_t out_tag) {
    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }
    advanced_pid_ctx_t *ctx = (advanced_pid_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    control_pid_init(&ctx->pid, kp, ki, kd);
    ctx->pid.setpoint = setpoint;
    ctx->pid.out_min = out_min;
    ctx->pid.out_max = out_max;
    ctx->output_tag = out_tag;
    ctx->last_ts = 0;

    snprintf(s->name, sizeof(s->name), "Advanced_PID");
    s->process = _pid_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

/**
 * @brief PID 算子工厂
 * @param def f1=Kp, f2=Ki, f3=Kd, u1=output_tag, s1=JSON(setpoint, out_min, out_max)
 */
pipeline_stage_t *stage_advanced_pid_create(double kp, double ki, double kd, double setpoint, double out_min, double out_max, uint32_t out_tag) {
    return _advanced_pid_build(NULL, kp, ki, kd, setpoint, out_min, out_max, out_tag);
}

pipeline_stage_t *stage_advanced_pid_create_in(pipeline_stage_storage_t *storage, double kp,
                                               double ki, double kd, double setpoint,
                                               double out_min, double out_max, uint32_t out_tag) {
    if (!storage) return NULL;
    return _advanced_pid_build(storage, kp, ki, kd, setpoint, out_min, out_max, out_tag);
}
