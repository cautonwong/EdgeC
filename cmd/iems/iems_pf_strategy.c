/**
 * @file iems_pf_strategy.c
 * @brief P5-03b c6: PF strategy-port adapter over the pure PF core.
 */

#include "iems_pf_strategy.h"

#include <string.h>

#include "iems_pf_command.h"
#include "iems_pf_gate.h"
#include "iems_pf_safety.h"

static void cfg_update(iems_pf_strategy_ctx_t *ctx, const iems_strategy_config_t *cfg) {
    iems_pf_cfg_t d;
    memset(&d, 0, sizeof d); /* zero padding so the memcmp below is defined */
    d.en_pf_ctrl = ctx->enabled ? 1 : 0;
    d.reactive_mode = cfg->u.pf.reactive_mode;
    d.pf_target = cfg->u.pf.pf_target;
    d.pf_deadband = cfg->u.pf.deadband;
    d.p_min_kw = cfg->u.pf.p_min_kw;
    d.start_delay_s = (int)cfg->u.pf.start_delay_s;
    d.hold_s = (int)cfg->u.pf.hold_s;
    d.control_cycle_s = (int)cfg->u.pf.cycle_s;
    if (ctx->have_cfg && memcmp(&d, &ctx->decision_cfg_cache, sizeof d) == 0) return;

    /* v3 keeps the PF state machine across a config reload; rebuild only the
     * derived config and its cache. */
    ctx->decision_cfg_cache = d;
    ctx->core_cfg.decision = d;
    ctx->core_cfg.cycle.safety = (iems_pf_safety_cfg_t){
        .pf_target = d.pf_target,
        .pf_deadband = d.pf_deadband,
        .hold_s = cfg->u.pf.hold_s,
        .backoff_factor = IEMS_PF_BACKOFF,
    };
    ctx->core_cfg.cycle.command = (iems_pf_command_cfg_t){
        .ramp_ratio = IEMS_PF_COMMAND_RAMP_RATIO_DEFAULT,
        .feedback_derate = IEMS_PF_COMMAND_FB_DERATE_DEFAULT,
    };
    ctx->core_cfg.cycle.gate = (iems_pf_gate_cfg_t){
        .hold_s = cfg->u.pf.hold_s,
        .settle_max_s = IEMS_PF_GATE_SETTLE_MAX_S,
    };
    ctx->have_cfg = true;
}

static iems_strategy_result_t pf_step(void *self, const iems_strategy_input_t *in,
                                      iems_strategy_output_t *out) {
    if (!out) return IEMS_STRAT_BAD_CONFIG;
    memset(out, 0, sizeof *out);
    if (in) out->setpoints.ts_ms = in->clock.ts_ms;
    if (!self || !in || !in->cfg) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return out->result;
    }

    iems_pf_strategy_ctx_t *ctx = self;
    if (!in->auto_mode) {
        out->result = IEMS_STRAT_IDLE;
        return out->result;
    }

    cfg_update(ctx, in->cfg);
    iems_pf_core_input_t core_in = {
        .now_ms = in->clock.ts_ms,
        .now_s = in->clock.ts_ms / 1000u,
        .p_kw = in->grid.p_kw,
        .q_kvar = in->grid.q_kvar,
        .pf = in->grid.pf,
        .meter_online = in->grid.online != 0,
        .pcs_online = in->system.all_online != 0,
        .q_avail_kvar = ctx->q_avail_kvar,
        .units = ctx->units,
        .unit_count = ctx->unit_count,
        .out_units = ctx->out_units,
    };
    iems_pf_core_decision_t decision = iems_pf_core_step(&ctx->core, &ctx->core_cfg, &core_in);
    ctx->core = decision.next_state;

    if (decision.verdict == IEMS_PF_CYCLE_BAD_CONFIG) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return out->result;
    }
    if (decision.status == IEMS_PF_STATE_DISABLED) {
        out->result = IEMS_STRAT_IDLE;
        return out->result;
    }

    out->result = IEMS_STRAT_OK;
    out->setpoints.valid_mask = IEMS_STRAT_OUT_PCS_Q;
    out->setpoints.pcs_q_kvar = decision.q_target_kvar;
    out->reason = decision.status == IEMS_PF_STATE_RUNNING ? "pf:running"
                  : decision.status == IEMS_PF_STATE_FAULT ? "pf:fault"
                                                           : "pf:standby";
    return out->result;
}

static const iems_strategy_ops_t PF_OPS = {.step = pf_step};

const iems_strategy_t *iems_pf_strategy(iems_pf_strategy_ctx_t *ctx) {
    static iems_strategy_t strategy = {
        .ops = &PF_OPS,
        .kind = IEMS_STRAT_PF,
        .role = IEMS_STRAT_ROLE_DECIDE,
        .period_ms = 1000,
    };
    strategy.self = ctx;
    return &strategy;
}
