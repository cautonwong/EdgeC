/**
 * @file iems_ev_strategy.h
 * @brief P5-03b c7: EV capacity strategy adapter for iems_strategy_group.
 *
 * Wraps iems_ev_phase_evaluate as one iems_strategy_t. The consumer owns the
 * clock, grid/system samples and the EV phase state; the adapter maps one port
 * snapshot into one phase tick and publishes only IEMS_STRAT_OUT_EV_LIMIT.
 * Nothing here duplicates a phase rule: trigger, overload and active stay in
 * the phase composer and its submodules.
 *
 * Mapping (ticket 业务规则 2):
 * - enabled = in->cfg->u.ev.enable && ctx->enabled. Either switch off, or
 *   !in->auto_mode, means IDLE with no output bit and no evaluate: the phase
 *   state is zeroed, so no ACTIVE phase, up trigger or prev_target survives
 *   the session. BAD_CONFIG (NULL/invalid cfg) does not reset.
 * - threshold = u.ev.max_load_kw when > 0, else ctx->grid_threshold_kw. The
 *   phase cfg has no threshold field, so the ticket's "keep the ctx value"
 *   needs this context default; the phase input carries the resolved value.
 * - overload start = u.ev.overload_start_kw when > 0, else
 *   ctx->phase_cfg.active_cfg.expansion_start_kw (the phase cfg is copied).
 *   The field is v3 pcu_start_threshold (strategy_chargingpile.c:624), the
 *   active stage's expansion_start, not pcu_target_power (v3 only logs that);
 *   the name keeps a config loader from mapping the wrong v3 field.
 * - samples: cp_current from in->system.ev_p_kw, cp_max from ctx->cp_max_kw,
 *   grid from in->grid.p_kw, apparent from in->grid.s_kva, grid-stability
 *   from ctx->grid_power_stable, max_grid from ctx->max_grid_kw, now from
 *   in->clock.ts_ms. s_kva is the grid meter's apparent power, the same
 *   sample as p/q/pf; the caller fills it every tick. ctx holds strategy
 *   state only, never a meter sample: the overload input has one source.
 * - exactly one iems_ev_phase_evaluate call per evaluated tick; its
 *   next_state is written back to ctx->phase.
 *
 * Output: OK carries only the EV_LIMIT bit and decision.target_kw; P/Q/PV/PF
 * bits and values stay zero. Phase BAD_CONFIG propagates as
 * IEMS_STRAT_BAD_CONFIG with the phase state preserved (phase guarantees
 * next_state == input state). reason is static: "ev:idle"/"ev:waiting" for an
 * INACTIVE phase, "ev:overload" when the active stage reports OVERLOAD,
 * "ev:active" otherwise, and "ev:idle" on the IDLE paths.
 *
 * Group slot: the group calls ev after PF and merges only the EV_LIMIT bit
 * when the slot returns OK. When the slot is absent (mode switch) the adapter
 * never runs, so the caller owns the same ctx reset; a stale phase state must
 * not survive a slot switch. v3 memsets its whole charging-pile manager on
 * every entry (:836, :844-848), so its phase never crosses a tick. EdgeC keeps
 * the state across ticks (the phase machine needs it) and adopts that
 * exit-reset intent for disabled/manual ticks; BAD_CONFIG is not a reset.
 *
 * Pure: no IO, no clock read, no globals, no allocation; all mutable state is
 * in ctx. The constructor returns one process-global static handle (one per
 * process, not one per instance) and refreshes its self pointer on every call,
 * matching the coordinator adapter pattern: build it immediately before use
 * and do not share it across threads or hold it across constructors.
 */

#ifndef IEMS_EV_STRATEGY_H
#define IEMS_EV_STRATEGY_H

#include <stdbool.h>

#include "iems_ev_phase.h"
#include "iems_strategy_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_ev_phase_state_t phase;
    iems_ev_phase_cfg_t phase_cfg; /* full EV settings from the consumer */
    double grid_threshold_kw;      /* default when u.ev.max_load_kw <= 0 */
    double cp_max_kw;              /* pcu_power_limit */
    double max_grid_kw;            /* p1 max sample */
    bool bess_active, grid_power_stable;
    bool enabled;
} iems_ev_strategy_ctx_t;

/* Returns the process-global static strategy with self = ctx, kind EV_CAPACITY,
 * role DECIDE, period 500 ms. A NULL ctx is kept and every step returns
 * IEMS_STRAT_BAD_CONFIG. */
const iems_strategy_t *iems_ev_strategy(iems_ev_strategy_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_EV_STRATEGY_H */
