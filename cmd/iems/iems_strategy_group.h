/**
 * @file iems_strategy_group.h
 * @brief P5-03d c4: fixed-order arbitration over injected strategy instances.
 *
 * Order per tick: soc_keep (OVERRIDE) -> economic (DECIDE) -> anti_rev (LIMIT)
 * -> pf (Q channel) -> ev (EV capacity channel). The group implements no
 * strategy; it only sequences the injected steps and merges their outputs.
 *
 * v3 correction: the contract §4.7 sketch returned early when SOC override
 * held, which skipped PF. In v3 the PF thread runs independently of
 * choose_func and of the SOC early return (microgridtopology_ac.c:2423-2428,
 * 3937-3946); PF controls reactive power while SOC controls active power.
 * Here SOC override skips economic and anti_rev only; PF still runs and
 * merges Q.
 *
 * P channel: exactly one source, soc_keep or economic (through anti_rev). The
 * adopted P output owns only P and PV: every other valid bit is stripped and
 * pcs_q_kvar/pf_target/ev_limit_kw are zeroed before the PF/EV slots merge, so
 * a P source cannot reach the Q, PF or EV channel (PF-fix-B rule 3). P and PV
 * bits and values pass through unchanged.
 * Q channel: PF merges only pcs_q_kvar and the IEMS_STRAT_OUT_PCS_Q bit; P,
 * PV and EV bits and the reason are never changed by PF.
 * EV channel: ev is called once after PF and merges only the
 * IEMS_STRAT_OUT_EV_LIMIT bit and ev_limit_kw when it returns OK; a non-OK
 * reply leaves final untouched, and a reply that also claims P/Q/PV/PF bits
 * or values cannot reach them. The four-slot result, setpoints and reason are
 * unchanged whether ev is absent, OK or failing.
 *
 * Pure: no IO, no clock, no globals, no allocation. Every non-NULL slot is
 * called at most once per tick; the five pointers must be distinct. Aliased
 * pointers are rejected with IEMS_STRAT_BAD_CONFIG before any call, so one
 * instance cannot be called twice in a step.
 *
 * reason: when a strategy supplies the adopted P output, its reason is
 * propagated verbatim (ticket 业务规则 2/4/5). The group supplies its own
 * static reason only when it synthesizes the output: "group:no-economic"
 * (业务规则 3). An economic step that returns non-OK contributes only its
 * return code: its setpoints stay zero and its reason stays NULL, because
 * contract §4.3 forbids a non-OK strategy from writing out.
 *
 * Failure paths: g, in or final NULL returns IEMS_STRAT_BAD_CONFIG and final
 * is not written. Otherwise final is zeroed before the alias check, so an
 * aliased group returns IEMS_STRAT_BAD_CONFIG with an all-zero final and no
 * strategy called; a caller can read final on every non-NULL return.
 */

#ifndef IEMS_STRATEGY_GROUP_H
#define IEMS_STRATEGY_GROUP_H

#include "iems_strategy_port.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Group structure holds pointers only; NULL = strategy absent. A present
 * strategy must have ops and ops->step set (port precondition). */
typedef struct {
    const iems_strategy_t *soc_keep;  /* OVERRIDE */
    const iems_strategy_t *economic;  /* DECIDE */
    const iems_strategy_t *anti_rev;  /* LIMIT */
    const iems_strategy_t *pf;        /* 独立 Q */
    const iems_strategy_t *ev;        /* 独立 EV capacity, 只并 EV_LIMIT */
} iems_strategy_group_t;

/* One arbitration tick. g, in and final must be non-NULL; otherwise returns
 * IEMS_STRAT_BAD_CONFIG without calling any strategy and without writing
 * final. Otherwise final is zeroed on entry; an aliased group returns
 * IEMS_STRAT_BAD_CONFIG with that all-zero final and no calls. Returns
 * final->result; when no strategy supplies a P output it is IEMS_STRAT_IDLE. */
iems_strategy_result_t iems_strategy_group_step(const iems_strategy_group_t *g,
                                                const iems_strategy_input_t *in,
                                                iems_strategy_output_t *final);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_GROUP_H */
