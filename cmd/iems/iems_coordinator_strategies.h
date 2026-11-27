/**
 * @file iems_coordinator_strategies.h
 * @brief P5-03b c4: coordinator-side adapters for the P5-03d c3 strategy group.
 *
 * The coordinator no longer decides P itself. Each evaluate_cycle* tick it
 * builds one input snapshot and calls iems_coordinator_apply_group(), which
 * runs iems_coordinator_group_step() exactly once and maps the adopted
 * setpoints to the coordinator's public outputs only on IEMS_STRAT_OK.
 *
 * Group order comes from iems_strategy_group.h (SOC OVERRIDE -> economic
 * DECIDE -> anti-rev LIMIT -> PF Q), which follows contract §4.7 with the c3
 * correction: SOC override skips economic and anti-rev, PF still merges Q.
 * This slice fills only the economic and anti-reverse slots:
 * - SOC slot NULL: the coordinator has no standalone iems_soc_keep_state_t or
 *   config; its SOC floor/ceiling already travel inside iems_td_config_t, and
 *   a second SOC decision would be a second source. Wiring waits for a real
 *   SOC-keep config source (residual).
 * - PF slot NULL: PF cycle is a separate slice; Q is never written here.
 *
 * Input context: the adapters read the port's clock/grid/system/limits and
 * take their exact second-of-day period table from in->consumer_ctx, which
 * may be NULL (no plan context: IDLE) or point to a
 * iems_coordinator_strategy_ctx_t. The port never interprets that pointer;
 * it is a consumer-owned context, not a strategy config, so in->cfg stays
 * NULL and no type is punned through it. The tail carries periods in seconds;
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

/* Coordinator adoption: one group step, then adopt PCS_P only when that bit is
 * set and PV_LIMIT when that bit is set, else full pv_kw. On any non-OK group
 * result the previous outputs are kept. Returns the group result. This is the
 * only place the coordinator copies group setpoints into its public outputs. */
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
