/**
 * @file iems_ev_strategy.c
 * @brief P5-03b c7: EV capacity strategy adapter for iems_strategy_group.
 */

#include "iems_ev_strategy.h"

#include <stddef.h>
#include <string.h>

static const char *ev_reason(const iems_ev_phase_decision_t *d) {
    if (d->phase == IEMS_EV_PHASE_ACTIVE) {
        return d->active_reason == IEMS_EV_ACTIVE_OVERLOAD ? "ev:overload" : "ev:active";
    }
    return d->trigger_reason == IEMS_EV_TRIGGER_WAITING ? "ev:waiting" : "ev:idle";
}

static iems_strategy_result_t ev_step(void *self, const iems_strategy_input_t *in,
                                      iems_strategy_output_t *out) {
    iems_ev_strategy_ctx_t *ctx = self;
    if (out != NULL) memset(out, 0, sizeof *out);
    if (ctx == NULL || in == NULL || out == NULL || in->cfg == NULL) {
        if (out != NULL) {
            out->result = IEMS_STRAT_BAD_CONFIG;
            if (in != NULL) out->setpoints.ts_ms = in->clock.ts_ms;
        }
        return IEMS_STRAT_BAD_CONFIG;
    }
    out->setpoints.ts_ms = in->clock.ts_ms;
    if (!in->auto_mode || !(in->cfg->u.ev.enable && ctx->enabled)) {
        out->result = IEMS_STRAT_IDLE;
        out->reason = "ev:idle";
        return IEMS_STRAT_IDLE;
    }

    iems_ev_phase_cfg_t cfg = ctx->phase_cfg;
    if (in->cfg->u.ev.target_kw > 0.0) {
        cfg.active_cfg.expansion_start_kw = in->cfg->u.ev.target_kw;
    }
    const double grid_threshold_kw = in->cfg->u.ev.max_load_kw > 0.0
                                         ? in->cfg->u.ev.max_load_kw
                                         : ctx->grid_threshold_kw;
    const iems_ev_phase_input_t phase_in = {
        .cp_current_kw = in->system.ev_p_kw,
        .cp_max_kw = ctx->cp_max_kw,
        .grid_kw = in->grid.p_kw,
        .grid_apparent_kw = ctx->grid_apparent_kw,
        .grid_threshold_kw = grid_threshold_kw,
        .max_grid_kw = ctx->max_grid_kw,
        .bess_active = ctx->bess_active,
        .grid_power_stable = ctx->grid_power_stable,
        .now_ms = in->clock.ts_ms,
    };
    const iems_ev_phase_decision_t decision =
        iems_ev_phase_evaluate(&cfg, &ctx->phase, &phase_in);
    ctx->phase = decision.next_state;
    if (decision.status != IEMS_EV_PHASE_OK) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        return out->result;
    }
    out->result = IEMS_STRAT_OK;
    out->setpoints.valid_mask = IEMS_STRAT_OUT_EV_LIMIT;
    out->setpoints.ev_limit_kw = decision.target_kw;
    out->reason = ev_reason(&decision);
    return out->result;
}

static const iems_strategy_ops_t EV_OPS = {.step = ev_step};

static iems_strategy_t g_ev = {
    .ops = &EV_OPS,
    .kind = IEMS_STRAT_EV_CAPACITY,
    .role = IEMS_STRAT_ROLE_DECIDE,
    .period_ms = 500u,
    .self = NULL,
};

const iems_strategy_t *iems_ev_strategy(iems_ev_strategy_ctx_t *ctx) {
    g_ev.self = ctx;
    return &g_ev;
}
