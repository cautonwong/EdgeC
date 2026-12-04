/**
 * @file iems_bess_cycle.c
 * @brief P5-03c: pure one-tick BESS expansion cycle.
 *
 * See the header for the composition order and the v3 reference.
 */

#include "iems_bess_cycle.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

iems_bess_cycle_status_t iems_bess_cycle_step(const iems_bess_cycle_state_t *st,
                                              const iems_bess_cycle_in_t *in,
                                              iems_bess_cycle_out_t *out) {
    if (out == NULL) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }

    /* Zero first and seed next_state from the input, so every BAD_CONFIG exit
     * below is already all-or-nothing. */
    memset(out, 0, sizeof(*out));
    if (st != NULL) {
        memcpy(&out->next_state, st, sizeof(*st));
    }

    if (st == NULL || in == NULL || !isfinite(in->target_kw) || !isfinite(in->end_kw) ||
        !isfinite(in->grid_kw) || !isfinite(in->pcs_power_kw) || !isfinite(in->cfg_target_kw) ||
        !isfinite(in->max_load_limit_kw) || !isfinite(in->discharge_max_kw) || in->now_s < 0) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }

    iems_bess_cycle_state_t next;
    memcpy(&next, st, sizeof(next));

    const iems_bess_expansion_in_t act_in = {
        .enable = in->en_powerexpansion,
        .grid_power_kw = in->grid_kw,
        .pcs_power_kw = in->pcs_power_kw,
        .target_kw = in->target_kw,
        .end_kw = in->end_kw,
        .now_ms = in->now_ms,
    };
    iems_bess_expansion_out_t act_out;
    if (iems_bess_expansion_step(&next.activation, &act_in, &act_out) != IEMS_BESS_EXPANSION_OK) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }

    if (!act_out.active) {
        out->mode = act_out.mode;
        memcpy(&out->next_state, &next, sizeof(next));
        return IEMS_BESS_CYCLE_OK;
    }

    double power_kw = 0.0;
    bool config_error = false;
    if (iems_bess_expansion_power_step(&next.ramp, &next.overload, true, in->cfg_target_kw,
                                       in->max_load_limit_kw, in->pile_power_stable, in->grid_kw,
                                       in->discharge_max_kw, in->pcs_power_kw, in->now_s, &power_kw,
                                       &config_error) != IEMS_BESS_EXPANSION_OK) {
        return IEMS_BESS_CYCLE_BAD_CONFIG;
    }

    out->active = true;
    out->mode = act_out.mode;
    out->power_kw = fmax(power_kw, 0.0);
    out->config_error = config_error;
    memcpy(&out->next_state, &next, sizeof(next));
    return IEMS_BESS_CYCLE_OK;
}
