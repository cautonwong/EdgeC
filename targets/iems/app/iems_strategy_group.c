/**
 * @file iems_strategy_group.c
 * @brief P5-03d c4: fixed-order arbitration over injected strategy instances.
 */

#include "iems_strategy_group.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

static bool group_aliased(const iems_strategy_group_t *g) {
    const iems_strategy_t *slots[5] = {g->soc_keep, g->economic, g->anti_rev, g->pf, g->ev};
    for (size_t i = 0; i < 5; i++) {
        for (size_t j = i + 1; j < 5; j++) {
            if (slots[i] != NULL && slots[i] == slots[j]) return true;
        }
    }
    return false;
}

iems_strategy_result_t iems_strategy_group_step(const iems_strategy_group_t *g,
                                                const iems_strategy_input_t *in,
                                                iems_strategy_output_t *final) {
    if (g == NULL || in == NULL || final == NULL) return IEMS_STRAT_BAD_CONFIG;
    memset(final, 0, sizeof *final);
    /* One instance cannot play two roles; reject before any call, so the
     * "each slot at most once" invariant cannot become a double call. The
     * zero above makes the rejected output deterministic for callers. */
    if (group_aliased(g)) return IEMS_STRAT_BAD_CONFIG;

    iems_strategy_output_t chosen;
    bool have_p = false;
    memset(&chosen, 0, sizeof chosen);

    /* SOC override owns P; a non-OK output is ignored entirely. */
    if (g->soc_keep != NULL) {
        iems_strategy_output_t keep;
        memset(&keep, 0, sizeof keep);
        if (g->soc_keep->ops->step(g->soc_keep->self, in, &keep) ==
            IEMS_STRAT_OK) {
            chosen = keep;
            have_p = true;
        }
    }

    if (!have_p && g->economic != NULL) {
        iems_strategy_output_t eco;
        memset(&eco, 0, sizeof eco);
        iems_strategy_result_t eco_rc = g->economic->ops->step(g->economic->self, in, &eco);
        if (eco_rc != IEMS_STRAT_OK) {
            /* Contract §4.3: a non-OK strategy must not write out, so its
             * buffer is not authoritative. Carry the return code and drop any
             * (non-compliant) setpoints, so a fault cannot inject a target. */
            chosen = (iems_strategy_output_t){.result = eco_rc};
        } else if (g->anti_rev != NULL) {
            iems_strategy_input_t limited = *in;
            limited.desired = &eco.setpoints;
            iems_strategy_output_t env;
            memset(&env, 0, sizeof env);
            chosen = g->anti_rev->ops->step(g->anti_rev->self, &limited, &env) ==
                             IEMS_STRAT_OK
                         ? env
                         : eco;
        } else {
            chosen = eco;
        }
        have_p = true;
    }

    if (have_p) {
        *final = chosen;
    } else {
        final->result = IEMS_STRAT_IDLE;
        final->reason = "group:no-economic";
        final->setpoints.ts_ms = in->clock.ts_ms;
    }

    /* PF-fix-B rule 3: the adopted P source owns only P/PV. Strip every other
     * channel bit and zero those values before the PF/EV slots merge, so Q/PF
     * and EV can only come from their own slots. */
    final->setpoints.valid_mask &=
        (uint32_t)(IEMS_STRAT_OUT_PCS_P | IEMS_STRAT_OUT_PV_LIMIT);
    final->setpoints.pcs_q_kvar = 0.0;
    final->setpoints.pf_target = 0.0;
    final->setpoints.ev_limit_kw = 0.0;

    /* PF is independent of the P channel: only the Q bit and Q value merge. */
    if (g->pf != NULL) {
        iems_strategy_output_t q;
        memset(&q, 0, sizeof q);
        if (g->pf->ops->step(g->pf->self, in, &q) == IEMS_STRAT_OK) {
            final->setpoints.valid_mask |= q.setpoints.valid_mask & IEMS_STRAT_OUT_PCS_Q;
            final->setpoints.pcs_q_kvar = q.setpoints.pcs_q_kvar;
        }
    }

    /* EV is its own channel: adopt only the EV_LIMIT bit and value, so a
     * reply that also claims P/Q/PV/PF cannot reach those channels. */
    if (g->ev != NULL) {
        iems_strategy_output_t e;
        memset(&e, 0, sizeof e);
        if (g->ev->ops->step(g->ev->self, in, &e) == IEMS_STRAT_OK) {
            final->setpoints.valid_mask |= e.setpoints.valid_mask & IEMS_STRAT_OUT_EV_LIMIT;
            final->setpoints.ev_limit_kw = e.setpoints.ev_limit_kw;
        }
    }

    return final->result;
}
