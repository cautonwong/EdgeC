/**
 * @file iems_soc_keep.c
 * @brief P5-03c: pure backup SOC-keep strategy decisions (stub for the red test).
 */

#include "iems_soc_keep.h"

iems_soc_keep_state_t iems_soc_keep_state_init(void) {
    iems_soc_keep_state_t state = {0};
    state.status = IEMS_SOC_KEEP_STATUS_INACTIVE;
    state.first = true;
    return state;
}

bool iems_soc_keep_resolve_thresholds(double active_soc_pct, double margin_pct,
                                      double *out_active_pct, double *out_inactive_pct) {
    (void)active_soc_pct;
    (void)margin_pct;
    (void)out_active_pct;
    (void)out_inactive_pct;
    return false;
}

iems_soc_keep_decision_t iems_soc_keep_evaluate(const iems_soc_keep_cfg_t *cfg,
                                                const iems_soc_keep_state_t *state,
                                                const iems_soc_keep_input_t *in) {
    (void)cfg;
    (void)in;
    iems_soc_keep_decision_t decision = {0};
    decision.next_state = state ? *state : iems_soc_keep_state_init();
    return decision;
}
