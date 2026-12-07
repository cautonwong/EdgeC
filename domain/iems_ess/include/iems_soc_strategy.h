/**
 * @file iems_soc_strategy.h
 * @brief P5-03b c5: iems_strategy_t adapter over the pure SOC-keep evaluator.
 *
 * Data shape: the caller owns one ctx per instance. It carries the evaluator
 * state and the last mapped cfg, so a tick is exactly one evaluate() call with
 * the cfg mapped from the port input. iems_soc_strategy() returns the
 * module-static strategy descriptor whose self is that ctx. The descriptor is a
 * single module-static object: one process owns at most one SOC-keep adapter,
 * reuse the same ctx on every tick, and never share it across threads. A
 * second iems_soc_strategy() call returns the same object and retargets self
 * for every holder, so it is not a factory for concurrent instances.
 *
 * cfg mapping (iems_strategy_config_t -> iems_soc_keep_cfg_t):
 *   enable               <- u.soc_keep.enable
 *   active_soc_pct       <- u.soc_keep.active_soc
 *   inactive_soc_pct     <- u.soc_keep.inactive_soc
 *   charge_power_kw      <- u.soc_keep.charge_kw
 *   max_charge_power_kw  <- in->limits.pcs_charge_max_kw (per-tick sample)
 *   delay_on_ms          <- u.soc_keep.debounce_ms > 0 ? debounce_ms : 3000
 *   delay_off_ms         <- same
 *
 * 3000 ms is the v3 default (strategy_sockeep.c:44
 * delay_trigger_bool_init(&delay_trigger, 3000, 3000, 0)); v3 does not expose
 * the delays as configuration.
 *
 * The user cfg epoch is enable, active/inactive SOC, charge and debounce. A
 * change to any of those, or the first tick, resets the evaluator state with
 * iems_soc_keep_state_init(), so a stale pending timer or ACTIVE state cannot
 * leak across a configuration change. max_charge_power_kw is a per-tick limit
 * sample and the mapped cfg always uses the latest one, but a changing sample
 * must not reset the epoch; otherwise a per-tick limit would restart the
 * pending timer forever. The cache is rewritten every tick.
 *
 * Output: max_charge_power_kw <= 0 returns IEMS_STRAT_BAD_CONFIG before any
 * mapping, with no valid bits and without touching the carried state; the
 * soc_keep module alone would accept 0 and publish OK P=0, which the group
 * would adopt over the economic strategy. ACTIVE and PENDING_OFF return
 * IEMS_STRAT_OK with only the PCS P bit
 * and the evaluator's signed target, so a 10 kW charge yields pcs_p_kw = -10
 * (正放负充). The evaluator already returns the negative-charge target, so the
 * adapter copies it and does not negate it; negating would produce +10 and
 * violate the ticket invariant pcs_p_kw <= 0. PENDING_OFF keeps charging
 * through the exit delay, matching v3 get_sockeep_status() returning true
 * until the delay expires (strategy_sockeep.c:120-125) and the v3 handler
 * writing the negative cfg.charge_power (strategy_sockeep.c:155-163). Every
 * other state returns IEMS_STRAT_IDLE with no valid bits; PENDING_ON is not
 * charging yet, so it has no opinion. DISABLED, UNSUPPORTED, STALE and
 * !auto_mode also return IDLE. BAD_CONFIG returns IEMS_STRAT_BAD_CONFIG. The
 * adapter never writes the Q, PV, PF or EV bits.
 *
 * Pure: no allocation, no wall clock, no IO; state lives only in ctx.
 */

#ifndef IEMS_SOC_STRATEGY_H
#define IEMS_SOC_STRATEGY_H

#include "iems_soc_keep.h"
#include "iems_strategy_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_soc_keep_state_t state;            /* carried across ticks */
    iems_soc_keep_cfg_t cfg_cache;          /* cfg mapped on the last evaluated tick */
    bool have_cfg;                          /* cfg_cache is valid */
    iems_soc_keep_strategy_t strategy_type; /* PERIOD_CTRL or PV_STORAGE */
} iems_soc_strategy_ctx_t;

/* Returns the module-static descriptor (kind SOC_KEEP, role OVERRIDE,
 * period 500 ms) with self = ctx. Call once per configuration; the ctx must be
 * zero-initialised by the caller before the first tick. */
const iems_strategy_t *iems_soc_strategy(iems_soc_strategy_ctx_t *ctx,
                                         iems_strategy_t *storage);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_SOC_STRATEGY_H */
