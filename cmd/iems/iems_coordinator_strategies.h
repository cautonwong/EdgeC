/**
 * @file iems_coordinator_strategies.h
 * @brief P5-03b c4: coordinator-side adapters for the P5-03d c3 strategy group.
 *
 * The coordinator no longer decides P itself. Each evaluate_cycle* tick it
 * builds one input snapshot and calls iems_coordinator_apply_group(), which
 * runs iems_coordinator_group_step() exactly once and maps each adopted
 * setpoint to the coordinator's public output by its valid bit. final is
 * zeroed at entry and every channel is gated by its own bit. When the P
 * channel is non-OK, the independent PF and EV channels still run and may set
 * their bits, while the P target keeps its previous value; the result code is
 * returned unchanged and recorded in coord->last_group_result.
 * This slice adds the Q and EV channels (P5-03b c8); the caller's five-slot
 * group supplies SOC/PF/EV, and the default group keeps the c4 two slots.
 * - SOC slot NULL in the default group: the coordinator has no standalone
 *   iems_soc_keep_state_t or config; its SOC floor/ceiling already travel
 *   inside iems_td_config_t. A caller port may supply the SOC slot.
 * - PF slot NULL in the default group: Q is written only when a caller's PF
 *   slot returns the Q bit.
 *
 * Input context: the adapters read the port's clock/grid/system/limits and
 * take their exact second-of-day period table from in->consumer_ctx, which
 * may be NULL (no plan context: IDLE) or point to a
 * iems_coordinator_strategy_ctx_t. The port never interprets that pointer;
 * it is a consumer-owned context, not a strategy config. The strategy cfg
 * travels separately as in->cfg, supplied by the caller's port or NULL in
 * the default path. The tail carries periods in seconds;
 * the port's iems_plan_t minute view would lose sub-minute boundaries that
 * iems_coordinator_evaluate_cycle_periods accepts.
 *
 * The constructors return a module-static instance whose self is the most
 * recent coordinator. Call the constructor immediately before use and do not
 * hold the pointer across coordinators; the product runs one coordinator on
 * one thread. Ops tables are static const; adapters allocate nothing, read no
 * wall clock and do no IO.
 *
 * Behavior differences against the pre-migration inline code are listed in
 * /tmp/p5-03b-c4/wt/verify.md (ticket 业务规则 4).
 */

#ifndef IEMS_COORDINATOR_STRATEGIES_H
#define IEMS_COORDINATOR_STRATEGIES_H

#include <stddef.h>
#include <stdint.h>

#include "iems_microgrid_coordinator.h"
#include "iems_strategy_group.h"
#include "iems_strategy_port.h"
#include "iems_tou_demand.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const iems_td_period_t *periods;
    size_t period_count;
} iems_coordinator_strategy_ctx_t;

/* One arbitration tick: g/in/final non-NULL, otherwise IEMS_STRAT_BAD_CONFIG
 * and final is not written. Returns final->result. */
iems_strategy_result_t iems_coordinator_group_step(const iems_strategy_group_t *g,
                                                   const iems_strategy_input_t *in,
                                                   iems_strategy_output_t *final);

/* Coordinator adoption: one group step, then map each channel by its valid bit
 * in final: PCS_P when set (else keep), PV_LIMIT when set (else pv_kw), PCS_Q
 * when set (else 0), EV_LIMIT when set (else 0 and has_ev_limit=false). final
 * is zeroed at entry, so a missing bit clears that channel. A non-OK P channel
 * does not stop the independent PF/EV channels: their bits and values still
 * map, and the result code is returned unchanged and written to
 * coord->last_group_result. A NULL g or in also records BAD_CONFIG when coord
 * is non-NULL. This is the only place the coordinator copies group setpoints
 * into its public outputs. */
iems_strategy_result_t iems_coordinator_apply_group(iems_microgrid_coordinator_t *coord,
                                                    const iems_strategy_group_t *g,
                                                    const iems_strategy_input_t *in,
                                                    double pv_kw);

/* Economic adapter (DECIDE): one iems_td_evaluate call, P target in
 * IEMS_STRAT_OUT_PCS_P. Missing consumer_ctx -> IDLE; bad ctx -> BAD_CONFIG. */
const iems_strategy_t *iems_coordinator_economic_strategy(iems_microgrid_coordinator_t *coord);

/* Anti-reverse adapter (LIMIT): envelopes in->desired P with the coordinator's
 * PID. Below the deadband and below the SOC ceiling it deepens charging; at or
 * above the ceiling it keeps P and emits IEMS_STRAT_OUT_PV_LIMIT instead. PID
 * integral/prev-error and the active flag live in the coordinator. A missing
 * desired P is BAD_CONFIG. */
const iems_strategy_t *iems_coordinator_anti_rev_strategy(iems_microgrid_coordinator_t *coord);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_COORDINATOR_STRATEGIES_H */
