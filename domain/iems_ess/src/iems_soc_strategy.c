/**
 * @file iems_soc_strategy.c
 * @brief P5-03b c5: iems_strategy_t adapter over the pure SOC-keep evaluator.
 */

#include "iems_soc_strategy.h"

#include <stddef.h>
#include <string.h>

#define SOC_STRATEGY_PERIOD_MS 500u
/* v3 strategy_sockeep.c:44 uses 3000/3000 and does not expose the delays. */
#define SOC_STRATEGY_DEFAULT_DEBOUNCE_MS 3000u

/* max_charge_power_kw is a per-tick limit sample, not a user cfg epoch; a new
 * sample must not restart the pending timer. */
static bool user_cfg_same(const iems_soc_keep_cfg_t *a, const iems_soc_keep_cfg_t *b) {
    return a->enable == b->enable && a->active_soc_pct == b->active_soc_pct &&
           a->inactive_soc_pct == b->inactive_soc_pct && a->charge_power_kw == b->charge_power_kw &&
           a->delay_on_ms == b->delay_on_ms && a->delay_off_ms == b->delay_off_ms;
}

static iems_soc_keep_cfg_t map_cfg(const iems_strategy_input_t *in) {
    const iems_strategy_config_t *user = in->cfg;
    uint32_t debounce_ms = user->u.soc_keep.debounce_ms > 0u
                               ? (uint32_t)user->u.soc_keep.debounce_ms
                               : SOC_STRATEGY_DEFAULT_DEBOUNCE_MS;
    iems_soc_keep_cfg_t cfg = {0};
    cfg.enable = user->u.soc_keep.enable;
    cfg.active_soc_pct = user->u.soc_keep.active_soc;
    cfg.inactive_soc_pct = user->u.soc_keep.inactive_soc;
    cfg.charge_power_kw = user->u.soc_keep.charge_kw;
    cfg.max_charge_power_kw = in->limits.pcs_charge_max_kw;
    cfg.delay_on_ms = debounce_ms;
    cfg.delay_off_ms = debounce_ms;
    return cfg;
}

static iems_strategy_result_t soc_step(void *self, const iems_strategy_input_t *in,
                                       iems_strategy_output_t *out) {
    if (self == NULL || in == NULL || out == NULL) return IEMS_STRAT_BAD_CONFIG;
    iems_soc_strategy_ctx_t *ctx = self;
    memset(out, 0, sizeof *out);
    out->setpoints.ts_ms = in->clock.ts_ms;

    if (in->cfg == NULL) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        out->reason = "soc:bad-config";
        return IEMS_STRAT_BAD_CONFIG;
    }
    if (!in->auto_mode) {
        out->result = IEMS_STRAT_IDLE;
        out->reason = "soc:idle";
        return IEMS_STRAT_IDLE;
    }
    /* The soc_keep module accepts max == 0, but an empty limit sample must not
     * publish OK P=0 and mask the economic strategy. */
    if (in->limits.pcs_charge_max_kw <= 0.0) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        out->reason = "soc:bad-config";
        return IEMS_STRAT_BAD_CONFIG;
    }

    iems_soc_keep_cfg_t cfg = map_cfg(in);
    if (!ctx->have_cfg || !user_cfg_same(&cfg, &ctx->cfg_cache)) {
        /* A stale pending timer or ACTIVE state must not survive a user cfg
         * change. */
        ctx->state = iems_soc_keep_state_init();
    }
    ctx->cfg_cache = cfg;
    ctx->have_cfg = true;

    iems_soc_keep_input_t keep_in = {
        .now_ms = in->clock.ts_ms,
        .soc_pct = in->system.soc_pct,
        .strategy_type = (int)ctx->strategy_type,
        .enabled = cfg.enable,
    };
    iems_soc_keep_decision_t decision = iems_soc_keep_evaluate(&cfg, &ctx->state, &keep_in);
    ctx->state = decision.next_state;

    if (decision.reason == IEMS_SOC_KEEP_REASON_BAD_CONFIG) {
        out->result = IEMS_STRAT_BAD_CONFIG;
        out->reason = "soc:bad-config";
        return IEMS_STRAT_BAD_CONFIG;
    }
    if (decision.reason == IEMS_SOC_KEEP_REASON_DISABLED ||
        decision.reason == IEMS_SOC_KEEP_REASON_UNSUPPORTED ||
        decision.reason == IEMS_SOC_KEEP_REASON_STALE) {
        out->result = IEMS_STRAT_IDLE;
        out->reason = "soc:idle";
        return IEMS_STRAT_IDLE;
    }

    switch (decision.next_state.status) {
        case IEMS_SOC_KEEP_STATUS_ACTIVE:
            out->reason = "soc:active-charge";
            break;
        case IEMS_SOC_KEEP_STATUS_PENDING_OFF:
            out->reason = "soc:pending-off";
            break;
        case IEMS_SOC_KEEP_STATUS_INACTIVE:
        case IEMS_SOC_KEEP_STATUS_PENDING_ON:
        default:
            out->result = IEMS_STRAT_IDLE;
            out->reason = "soc:idle";
            return IEMS_STRAT_IDLE;
    }
    out->result = IEMS_STRAT_OK;
    out->setpoints.valid_mask |= IEMS_STRAT_OUT_PCS_P;
    /* The evaluator already returns the negative-charge target (正放负充). */
    out->setpoints.pcs_p_kw = decision.target_power_kw;
    return IEMS_STRAT_OK;
}

static const iems_strategy_ops_t SOC_KEEP_OPS = {.step = soc_step};

const iems_strategy_t *iems_soc_strategy(iems_soc_strategy_ctx_t *ctx,
                                         iems_strategy_t *storage) {
    if (!storage) return NULL;
    iems_strategy_t *strategy = storage;
    *strategy = (iems_strategy_t){
        .ops = &SOC_KEEP_OPS,
        .kind = IEMS_STRAT_SOC_KEEP,
        .role = IEMS_STRAT_ROLE_OVERRIDE,
        .period_ms = SOC_STRATEGY_PERIOD_MS,
    };
    strategy->self = ctx;
    return strategy;
}
