/**
 * @file iems_pf_strategy.c
 * @brief P5-03b c6: PF strategy-port adapter over the pure PF core.
 */

#include "iems_pf_strategy.h"

#include <math.h>
#include <string.h>

#include "iems_pf_command.h"
#include "iems_pf_gate.h"
#include "iems_pf_safety.h"

/* Boundary validation: a non-finite mapped double is BAD_CONFIG on every
 * path, before the core's own fallbacks can hide it. */
static bool pf_cfg_finite(const iems_strategy_config_t *cfg) {
    return isfinite(cfg->u.pf.pf_target) && isfinite(cfg->u.pf.deadband) &&
           isfinite(cfg->u.pf.p_min_kw);
}

/* v3 pf_load_config fallbacks (strategy_pf_ctrl.c:97-118): an out-of-range
 * port value becomes the v3 default instead of failing the tick. The port's
 * time fields are unsigned, so the v3 lower bounds are unreachable; a value
 * that would wrap the int cast is caught by the upper bound. */
static double pf_deadband_fallback(double v) {
    return (v < IEMS_PF_DEFAULT_DEADBAND - 1e-6 || v > 0.2 + 1e-6)
               ? IEMS_PF_DEFAULT_DEADBAND
               : v;
}

static uint32_t pf_hold_fallback(uint32_t v) {
    return (v < 1u || v > 30u) ? IEMS_PF_DEFAULT_HOLD_S : v;
}

static uint32_t pf_cycle_fallback(uint32_t v) {
    /* v3 falls back to 1 s here, not the 2 s runtime default. */
    return (v < 1u || v > 10u) ? 1u : v;
}

static uint32_t pf_start_delay_fallback(uint32_t v) {
    return v > 60u ? IEMS_PF_DEFAULT_START_DELAY_S : v;
}

static double pf_p_min_fallback(double v) {
    return v > 0.0 ? v : IEMS_PF_DEFAULT_P_MIN_KW;
}

static void cfg_update(iems_pf_strategy_ctx_t *ctx, const iems_strategy_config_t *cfg) {
    const double deadband = pf_deadband_fallback(cfg->u.pf.deadband);
    const uint32_t hold_s = pf_hold_fallback(cfg->u.pf.hold_s);
    const uint32_t cycle_s = pf_cycle_fallback(cfg->u.pf.cycle_s);
    const uint32_t start_delay_s = pf_start_delay_fallback(cfg->u.pf.start_delay_s);

    iems_pf_cfg_t d;
    memset(&d, 0, sizeof d); /* zero padding so the memcmp below is defined */
    d.en_pf_ctrl = ctx->enabled ? 1 : 0;
    d.reactive_mode = cfg->u.pf.reactive_mode;
    d.pf_target = cfg->u.pf.pf_target;
    d.pf_deadband = deadband;
    d.p_min_kw = pf_p_min_fallback(cfg->u.pf.p_min_kw);
    d.start_delay_s = (int)start_delay_s;
    d.hold_s = (int)hold_s;
    d.control_cycle_s = (int)cycle_s;
    if (ctx->have_cfg && memcmp(&d, &ctx->decision_cfg_cache, sizeof d) == 0) return;

    /* v3 keeps the PF state machine across a config reload; rebuild only the
     * derived config and its cache. */
    ctx->decision_cfg_cache = d;
    ctx->core_cfg.decision = d;
    ctx->core_cfg.cycle.safety = (iems_pf_safety_cfg_t){
        .pf_target = d.pf_target,
        .pf_deadband = deadband,
        .hold_s = hold_s,
        .backoff_factor = IEMS_PF_BACKOFF,
    };
    ctx->core_cfg.cycle.command = (iems_pf_command_cfg_t){
        .ramp_ratio = IEMS_PF_COMMAND_RAMP_RATIO_DEFAULT,
        .feedback_derate = IEMS_PF_COMMAND_FB_DERATE_DEFAULT,
    };
    ctx->core_cfg.cycle.gate = (iems_pf_gate_cfg_t){
        .hold_s = hold_s,
        .settle_max_s = IEMS_PF_GATE_SETTLE_MAX_S,
    };
    ctx->have_cfg = true;
}

/* v3 pf_load_config target fallback, mirrored so the change detector compares
 * the value the core actually resolves (iems_pf_decision.c). */
static double pf_target_effective(double target) {
    const double magnitude = fabs(target);
    if (magnitude < 0.8 || magnitude > 1.0) {
        return target < 0.0 ? -IEMS_PF_DEFAULT_PF_TARGET : IEMS_PF_DEFAULT_PF_TARGET;
    }
    return target;
}

static iems_strategy_result_t pf_step(void *self, const iems_strategy_input_t *in,
                                      iems_strategy_output_t *out) {
    if (!out) return IEMS_STRAT_BAD_CONFIG;
    memset(out, 0, sizeof *out);
    if (in) out->setpoints.ts_ms = in->clock.ts_ms;
    if (!self) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return out->result;
    }

    iems_pf_strategy_ctx_t *ctx = self;
    /* Rule 6: per-tick bookkeeping never leaks from the previous tick, not
     * even on an early BAD_CONFIG return. self NULL cannot clear anything. */
    ctx->last_committed = false;
    ctx->last_out_count = 0;
    if (!in || !in->cfg) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return out->result;
    }
    if (!pf_cfg_finite(in->cfg)) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return out->result;
    }
    if (!in->auto_mode || !ctx->enabled) {
        /* v3 thread :1052-1058: mode/EnPFCtrl off parks DISABLED and clears
         * the command, so a re-enable starts from zero. */
        ctx->core.decision.state = IEMS_PF_STATE_DISABLED;
        ctx->core.cycle.q_cmd_model = 0.0;
        ctx->core.cycle.q_last_cmd = 0.0;
        out->result = IEMS_STRAT_IDLE;
        return out->result;
    }

    cfg_update(ctx, in->cfg);

    /* Rule 1: cache the effective target and arm a reset on a real change.
     * A hold beat still republishes the old command; the next core beat
     * performs the reset (v3 :967-990). */
    const double target = pf_target_effective(in->cfg->u.pf.pf_target);
    if (ctx->have_target && fabs(target - ctx->last_target) > 0.001) {
        ctx->pending_target_reset = true;
    }
    ctx->last_target = target;
    ctx->have_target = true;

    /* Rule 2: v3 runs the PF state machine once per control_cycle_s. Between
     * beats the adapter republishes the held model command; it never advances
     * the core, its state or last_step_ms. */
    const uint64_t now_ms = in->clock.ts_ms;
    const uint64_t period_ms = (uint64_t)ctx->core_cfg.decision.control_cycle_s * 1000u;
    if (ctx->stepped &&
        (now_ms < ctx->last_step_ms || now_ms - ctx->last_step_ms < period_ms)) {
        if (ctx->core.decision.state == IEMS_PF_STATE_DISABLED) {
            out->result = IEMS_STRAT_IDLE;
            return out->result;
        }
        out->result = IEMS_STRAT_OK;
        out->setpoints.valid_mask = IEMS_STRAT_OUT_PCS_Q;
        out->setpoints.pcs_q_kvar = ctx->core.cycle.q_cmd_model;
        out->reason = "pf:hold";
        return out->result;
    }
    ctx->stepped = true;
    ctx->last_step_ms = now_ms;

    if (ctx->pending_target_reset) {
        ctx->pending_target_reset = false;
        iems_pf_core_reset_command(&ctx->core);
        if (ctx->core.decision.state == IEMS_PF_STATE_DISABLED) {
            out->result = IEMS_STRAT_IDLE;
            return out->result;
        }
        /* v3 :985-990 actively sends 0 and clears the old anchor; the next
         * beat re-decides on the new target. */
        out->result = IEMS_STRAT_OK;
        out->setpoints.valid_mask = IEMS_STRAT_OUT_PCS_Q;
        out->setpoints.pcs_q_kvar = 0.0;
        out->reason = "pf:target-reset";
        return out->result;
    }

    iems_pf_alloc_out_t shadow[IEMS_PF_ALLOC_MAX_UNITS];
    iems_pf_core_input_t core_in = {
        .now_ms = in->clock.ts_ms,
        .now_s = in->clock.ts_ms / 1000u + 1u,
        .p_kw = in->grid.p_kw,
        .q_kvar = in->grid.q_kvar,
        .pf = in->grid.pf,
        .meter_online = in->grid.online != 0,
        .pcs_online = in->system.any_pcs_online != 0,
        .q_avail_kvar = ctx->q_avail_kvar,
        .units = ctx->units,
        .unit_count = ctx->unit_count,
        /* Shadow so a failed or held tick cannot overwrite the consumer
         * array; NULL keeps the core's dispatch requirement when the consumer
         * has not supplied out_units. */
        .out_units = ctx->out_units ? shadow : NULL,
    };
    iems_pf_core_decision_t decision = iems_pf_core_step(&ctx->core, &ctx->core_cfg, &core_in);
    ctx->core = decision.next_state;
    ctx->last_committed = decision.committed && decision.out_count > 0;
    ctx->last_out_count = ctx->last_committed ? decision.out_count : 0;
    if (ctx->last_committed) {
        memcpy(ctx->out_units, shadow, ctx->last_out_count * sizeof shadow[0]);
    }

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
        /* Metadata only: the adapter paces the core on the port cfg cycle_s. */
        .period_ms = 1000,
    };
    strategy.self = ctx;
    return &strategy;
}
