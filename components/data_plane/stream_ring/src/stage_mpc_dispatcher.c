/**
 * @file stage_mpc_dispatcher.c
 * @brief 基于 MPC 的能量调度算子
 */

#include "stream_engine.h"
#include "edge_linalg.h"
#include "edge_control.h"
#include "edge_log.h"
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

#define MPC_HORIZON 5

#define MPC_MAT_BUF(name, cells) \
    union {                      \
        max_align_t _align;      \
        uint8_t raw[EDGE_MATRIX_STORAGE_BYTES(cells)]; \
    } name

typedef struct {
    uint32_t soc_tag;
    uint32_t out_pcs_tag;
    double dt;
    double capacity_ah;
    double target_soc;
    uint32_t horizon;

    edge_matrix_t *A, *B, *Q, *R;
    edge_matrix_t *A_cons, *b_cons;
    edge_matrix_t *x0;
    edge_matrix_t *H, *f;
    edge_matrix_t *u_opt;

    MPC_MAT_BUF(A_buf, 1);
    MPC_MAT_BUF(B_buf, 1);
    MPC_MAT_BUF(Q_buf, 1);
    MPC_MAT_BUF(R_buf, 1);
    MPC_MAT_BUF(A_cons_buf, 2 * MPC_HORIZON);
    MPC_MAT_BUF(b_cons_buf, 2);
    MPC_MAT_BUF(x0_buf, 1);
    MPC_MAT_BUF(H_buf, MPC_HORIZON * MPC_HORIZON);
    MPC_MAT_BUF(f_buf, MPC_HORIZON);
    MPC_MAT_BUF(u_opt_buf, MPC_HORIZON);
} mpc_dispatcher_ctx_t;

_Static_assert(sizeof(mpc_dispatcher_ctx_t) <= 2048, "mpc_dispatcher ctx exceeds stage state storage");

static stage_ret_t _mpc_dispatcher_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    mpc_dispatcher_ctx_t *ctx = (mpc_dispatcher_ctx_t *)stage->priv_state;
    if (!ctx || ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_ERROR;

    if (ev->tag_id == ctx->soc_tag) {
        double current_soc = ev->payload.val.f / 100.0; // Assume input is 0-100%
        LOG_DEBUG(LOG_CAT_CORE, "MPC_DISPATCH: Received SOC %.2f%%", ev->payload.val.f);
        edge_matrix_set(ctx->x0, 0, 0, current_soc - ctx->target_soc); // Error state

        // 1. 构造 QP 问题
        control_mpc_formulate(ctx->A, ctx->B, ctx->Q, ctx->R, ctx->x0, ctx->horizon, ctx->H, ctx->f);

        // 2. 求解 QP (极小化 1/2 u'Hu + f'u)
        // 此处暂未加入约束 A_cons * u <= b_cons，Hildreth 仅演示无约束或简单界限
        control_qp_solve_hildreth(ctx->H, ctx->f, ctx->A_cons, ctx->b_cons, ctx->u_opt);

        // 3. 取第一个控制量
        double p_pcs = edge_matrix_get(ctx->u_opt, 0, 0);
        LOG_INFO(LOG_CAT_CORE, "MPC_DISPATCH: Optimal P_PCS = %.2f A", p_pcs);

        ev->tag_id = ctx->out_pcs_tag;
        ev->payload.val.f = p_pcs;
        return STAGE_OK;
    }

    return STAGE_DROP;
}

/* Construction uses only caller/ctx storage: node is caller storage when
 * provided, otherwise a single calloc'd node with the ctx in storage_state. */
static pipeline_stage_t *_mpc_dispatcher_build(pipeline_stage_storage_t *storage,
                                               uint32_t soc_tag, uint32_t out_pcs_tag, double dt,
                                               double capacity_ah, double target_soc) {
    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }

    mpc_dispatcher_ctx_t *ctx = (mpc_dispatcher_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));
    ctx->soc_tag = soc_tag;
    ctx->out_pcs_tag = out_pcs_tag;
    ctx->dt = dt > 0 ? dt : 1.0;
    ctx->capacity_ah = capacity_ah > 0 ? capacity_ah : 100.0;
    ctx->target_soc = target_soc / 100.0;
    ctx->horizon = MPC_HORIZON;

    // 状态空间模型: x(k+1) = A*x(k) + B*u(k)
    // SOC(k+1) = SOC(k) + (P * dt) / (Capacity * Voltage * 3600)
    // 简化: B = dt / Capacity_Ah_in_seconds
    ctx->A = edge_matrix_init_in(ctx->A_buf.raw, sizeof(ctx->A_buf.raw), 1, 1);
    ctx->B = edge_matrix_init_in(ctx->B_buf.raw, sizeof(ctx->B_buf.raw), 1, 1);
    ctx->Q = edge_matrix_init_in(ctx->Q_buf.raw, sizeof(ctx->Q_buf.raw), 1, 1);
    ctx->R = edge_matrix_init_in(ctx->R_buf.raw, sizeof(ctx->R_buf.raw), 1, 1);
    ctx->A_cons = edge_matrix_init_in(ctx->A_cons_buf.raw, sizeof(ctx->A_cons_buf.raw), 2,
                                      ctx->horizon);
    ctx->b_cons = edge_matrix_init_in(ctx->b_cons_buf.raw, sizeof(ctx->b_cons_buf.raw), 2, 1);
    ctx->x0 = edge_matrix_init_in(ctx->x0_buf.raw, sizeof(ctx->x0_buf.raw), 1, 1);
    ctx->H = edge_matrix_init_in(ctx->H_buf.raw, sizeof(ctx->H_buf.raw), ctx->horizon,
                                 ctx->horizon);
    ctx->f = edge_matrix_init_in(ctx->f_buf.raw, sizeof(ctx->f_buf.raw), ctx->horizon, 1);
    ctx->u_opt = edge_matrix_init_in(ctx->u_opt_buf.raw, sizeof(ctx->u_opt_buf.raw), ctx->horizon,
                                     1);
    if (!ctx->A || !ctx->B || !ctx->Q || !ctx->R || !ctx->A_cons || !ctx->b_cons || !ctx->x0 ||
        !ctx->H || !ctx->f || !ctx->u_opt) {
        if (!storage) free(s);
        return NULL;
    }

    edge_matrix_set(ctx->A, 0, 0, 1.0);
    edge_matrix_set(ctx->B, 0, 0, ctx->dt / (ctx->capacity_ah * 3600.0));
    edge_matrix_set(ctx->Q, 0, 0, 1000.0); // 惩罚 SOC 偏差
    edge_matrix_set(ctx->R, 0, 0, 0.1);    // 惩罚控制能量
    edge_matrix_set(ctx->b_cons, 0, 0, 1e9);
    edge_matrix_set(ctx->b_cons, 1, 0, 1e9);

    snprintf(s->name, 31, "MPC_DISPATCH");
    s->process = _mpc_dispatcher_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

/**
 * @brief MPC 调度算子工厂
 * @param def u1=soc_tag, u3=out_pcs_tag, f1=dt, f2=capacity_ah, f3=target_soc
 */
pipeline_stage_t *stage_mpc_dispatcher_create(uint32_t soc_tag, uint32_t out_pcs_tag, double dt,
                                              double capacity_ah, double target_soc) {
    return _mpc_dispatcher_build(NULL, soc_tag, out_pcs_tag, dt, capacity_ah, target_soc);
}

pipeline_stage_t *stage_mpc_dispatcher_create_in(pipeline_stage_storage_t *storage,
                                                 uint32_t soc_tag, uint32_t out_pcs_tag, double dt,
                                                 double capacity_ah, double target_soc) {
    if (!storage) return NULL;
    return _mpc_dispatcher_build(storage, soc_tag, out_pcs_tag, dt, capacity_ah, target_soc);
}

pipeline_stage_t *stage_mpc_dispatch_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    return stage_mpc_dispatcher_create(def->params.u1, def->params.u3, def->params.f1, def->params.f2, def->params.f3);
}
