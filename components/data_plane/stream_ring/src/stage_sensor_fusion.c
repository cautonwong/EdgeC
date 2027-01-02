/**
 * @file stage_sensor_fusion.c
 * @brief 工业级传感器融合算子 (IMU + GPS EKF)
 */

#include "stream_engine.h"
#include "edge_linalg.h"
#include "edge_control.h"
#include "edge_log.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define FUSION_MAT_BUF(name, cells) \
    union {                         \
        max_align_t _align;         \
        uint8_t raw[EDGE_MATRIX_STORAGE_BYTES(cells)]; \
    } name

typedef struct {
    control_ekf_t ekf;
    uint32_t imu_tag;
    uint32_t gps_tag;
    uint32_t output_tag;

    edge_matrix_t *F, *H, *B, *u, *z;
    edge_matrix_t *hx; /* residual/temporary matrix, inlined to avoid per-message allocation */
    uint64_t last_ts;

    FUSION_MAT_BUF(x_buf, 2);
    FUSION_MAT_BUF(P_buf, 4);
    FUSION_MAT_BUF(Q_buf, 4);
    FUSION_MAT_BUF(R_buf, 1);
    FUSION_MAT_BUF(F_buf, 4);
    FUSION_MAT_BUF(H_buf, 2);
    FUSION_MAT_BUF(B_buf, 2);
    FUSION_MAT_BUF(u_buf, 1);
    FUSION_MAT_BUF(z_buf, 1);
    FUSION_MAT_BUF(hx_buf, 1);
} fusion_st_t;

_Static_assert(sizeof(fusion_st_t) <= 2048, "sensor_fusion ctx exceeds stage state storage");

/**
 * @brief 传感器融合处理
 */
static stage_ret_t _fusion_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    fusion_st_t *ctx = (fusion_st_t *)stage->priv_state;
    if (!ctx) return STAGE_ERROR;

    uint64_t now = ev->ts;
    double dt = 0.01;
    if (ctx->last_ts != 0) {
        dt = (now > ctx->last_ts) ? (double)(now - ctx->last_ts) / 1e9 : 0.0;
    }
    if (dt <= 0) dt = 0.001;
    ctx->last_ts = now;

    if (ev->tag_id == ctx->imu_tag && ev->type == PIPEMSG_TYPE_BATCH) {
        if (!ev->payload.batch.local || !ev->payload.batch.local->values ||
            ev->payload.batch.local->count < 1) return STAGE_ERROR;
        double *data = (double *)ev->payload.batch.local->values;
        double acc = data[0];

        // 1. 手动更新状态 x (f(x, u))
        // pos = pos + vel*dt + 0.5*acc*dt^2
        // vel = vel + acc*dt
        double pos = edge_matrix_get(ctx->ekf.x, 0, 0);
        double vel = edge_matrix_get(ctx->ekf.x, 1, 0);
        edge_matrix_set(ctx->ekf.x, 0, 0, pos + vel * dt + 0.5 * acc * dt * dt);
        edge_matrix_set(ctx->ekf.x, 1, 0, vel + acc * dt);

        // 2. 更新协方差 P (预测步)
        edge_matrix_set(ctx->F, 0, 1, dt);
        control_ekf_predict(&ctx->ekf, ctx->F, NULL, NULL);

        return STAGE_DROP;
    }
    else if (ev->tag_id == ctx->gps_tag && ev->type == PIPEMSG_TYPE_BATCH) {
        // 输出 [位置, 速度] 覆盖输入缓冲，count 需容纳 2 个 double
        if (!ev->payload.batch.local || !ev->payload.batch.local->values ||
            ev->payload.batch.local->count < 2) return STAGE_ERROR;
        double *data = (double *)ev->payload.batch.local->values;
        edge_matrix_set(ctx->z, 0, 0, data[0]); // Observed Pos

        // 3. 计算残差并校正 (hx 复用于预测观测与残差)
        edge_matrix_mul(ctx->H, ctx->ekf.x, ctx->hx);
        edge_matrix_sub(ctx->z, ctx->hx, ctx->hx); // reuse hx for residual y

        control_ekf_correct(&ctx->ekf, ctx->H, ctx->hx);

        ev->tag_id = ctx->output_tag;
        data[0] = edge_matrix_get(ctx->ekf.x, 0, 0); // Fused Pos
        data[1] = edge_matrix_get(ctx->ekf.x, 1, 0); // Fused Vel
        ev->payload.batch.local->count = 2;
        return STAGE_OK;
    }

    return STAGE_DROP;
}

/* Construction uses only caller/ctx storage: node is caller storage when
 * provided, otherwise a single calloc'd node with the ctx in storage_state. */
static pipeline_stage_t *_fusion_build(pipeline_stage_storage_t *storage, uint32_t imu_tag,
                                       uint32_t gps_tag, uint32_t out_tag) {
    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }

    fusion_st_t *ctx = (fusion_st_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));
    ctx->imu_tag = imu_tag;
    ctx->gps_tag = gps_tag;
    ctx->output_tag = out_tag;

    ctx->ekf.n = 2;
    ctx->ekf.x = edge_matrix_init_in(ctx->x_buf.raw, sizeof(ctx->x_buf.raw), 2, 1);
    ctx->ekf.P = edge_matrix_init_in(ctx->P_buf.raw, sizeof(ctx->P_buf.raw), 2, 2);
    ctx->ekf.Q = edge_matrix_init_in(ctx->Q_buf.raw, sizeof(ctx->Q_buf.raw), 2, 2);
    ctx->ekf.R = edge_matrix_init_in(ctx->R_buf.raw, sizeof(ctx->R_buf.raw), 1, 1);
    ctx->F = edge_matrix_init_in(ctx->F_buf.raw, sizeof(ctx->F_buf.raw), 2, 2);
    ctx->H = edge_matrix_init_in(ctx->H_buf.raw, sizeof(ctx->H_buf.raw), 1, 2);
    ctx->B = edge_matrix_init_in(ctx->B_buf.raw, sizeof(ctx->B_buf.raw), 2, 1);
    ctx->u = edge_matrix_init_in(ctx->u_buf.raw, sizeof(ctx->u_buf.raw), 1, 1);
    ctx->z = edge_matrix_init_in(ctx->z_buf.raw, sizeof(ctx->z_buf.raw), 1, 1);
    ctx->hx = edge_matrix_init_in(ctx->hx_buf.raw, sizeof(ctx->hx_buf.raw), 1, 1);
    if (!ctx->ekf.x || !ctx->ekf.P || !ctx->ekf.Q || !ctx->ekf.R || !ctx->F || !ctx->H ||
        !ctx->B || !ctx->u || !ctx->z || !ctx->hx) {
        if (!storage) free(s);
        return NULL;
    }

    edge_matrix_identity(ctx->ekf.P);
    edge_matrix_scale(ctx->ekf.P, 1.0);
    edge_matrix_set(ctx->ekf.Q, 0, 0, 0.0001);
    edge_matrix_set(ctx->ekf.Q, 1, 1, 0.0001);
    edge_matrix_set(ctx->ekf.R, 0, 0, 0.1);

    edge_matrix_identity(ctx->F);
    edge_matrix_set(ctx->H, 0, 0, 1.0);

    strncpy(s->name, "SENSOR_FUSION", 31);
    s->process = _fusion_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

pipeline_stage_t *stage_sensor_fusion_create(uint32_t imu_tag, uint32_t gps_tag, uint32_t out_tag) {
    return _fusion_build(NULL, imu_tag, gps_tag, out_tag);
}

pipeline_stage_t *stage_sensor_fusion_create_in(pipeline_stage_storage_t *storage, uint32_t imu_tag,
                                                uint32_t gps_tag, uint32_t out_tag) {
    if (!storage) return NULL;
    return _fusion_build(storage, imu_tag, gps_tag, out_tag);
}

pipeline_stage_t *stage_sensor_fusion_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    return stage_sensor_fusion_create(def->params.u1, def->params.u2, def->params.u3);
}
