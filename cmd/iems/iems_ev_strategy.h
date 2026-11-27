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
 * - enabled = in->cfg->u.ev.enable && ctx->enabled. Either switch off means
 *   IDLE, no output bit, and the phase state is not advanced: evaluate is not
 *   called. !in->auto_mode is IDLE the same way.
 * - threshold = u.ev.max_load_kw when > 0, else ctx->grid_threshold_kw. The
 *   phase cfg has no threshold field, so the ticket's "keep the ctx value"
 *   needs this context default; the phase input carries the resolved value.
 * - expansion start = u.ev.target_kw when > 0, else
 *   ctx->phase_cfg.active_cfg.expansion_start_kw (the phase cfg is copied).
 * - samples: cp_current from in->system.ev_p_kw, cp_max from ctx->cp_max_kw,
 *   grid from in->grid.p_kw, apparent/grid-stability from ctx, max_grid from
 *   ctx->max_grid_kw, now from in->clock.ts_ms.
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
 * Group slot caveat: the ticket baseline (8f49f4fc) has
 * soc_keep/economic/anti_rev/pf and no EV field, and this ticket does not
 * modify the group. The adapter is role DECIDE, so this slice exercises it in
 * the group's DECIDE (economic) slot; the group copies its EV-only output
 * through unchanged, leaving P/Q untouched. That one-slot check proves the
 * bits, not the arbitration: in a real group with soc_keep/anti_rev present,
 * the DECIDE slot is the P channel and the EV-only output can be enveloped or
 * discarded (a SOC override skips it; an anti-rev OK reply replaces it). The
 * EV slot added on the integration branch after this baseline is the correct
 * production home; wiring it is a follow-up, not part of this ticket.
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
    double grid_apparent_kw;       /* overload sample */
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
