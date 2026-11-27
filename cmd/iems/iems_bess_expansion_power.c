/**
 * @file iems_bess_expansion_power.c
 * @brief P5-03c: pure BESS expansion power steps (red stub).
 *
 * See the header for the rules and the v3 reference.
 */

#include "iems_bess_expansion_power.h"

#include <stddef.h>

iems_bess_expansion_status_t iems_bess_expansion_target_step(
    iems_bess_expansion_ramp_state_t *st, double cfg_target_kw, double max_load_limit_kw,
    bool pile_power_stable, double *out_target_kw, bool *out_config_error) {
    (void)st;
    (void)cfg_target_kw;
    (void)max_load_limit_kw;
    (void)pile_power_stable;
    if (out_target_kw != NULL) *out_target_kw = 0.0;
    if (out_config_error != NULL) *out_config_error = false;
    return IEMS_BESS_EXPANSION_BAD_CONFIG;
}

iems_bess_expansion_status_t iems_bess_expansion_overload_step(
    iems_bess_expansion_overload_state_t *st, double grid_kw, double target_max_kw,
    double filter_kw, double pcs_max_kw, double pcs_min_kw, double pcs_output_kw,
    double target_kw, bool reset, int64_t now_s, double *out_pcs_power_kw) {
    (void)st;
    (void)grid_kw;
    (void)target_max_kw;
    (void)filter_kw;
    (void)pcs_max_kw;
    (void)pcs_min_kw;
    (void)pcs_output_kw;
    (void)target_kw;
    (void)reset;
    (void)now_s;
    if (out_pcs_power_kw != NULL) *out_pcs_power_kw = 0.0;
    return IEMS_BESS_EXPANSION_BAD_CONFIG;
}

iems_bess_expansion_status_t iems_bess_expansion_power_step(
    iems_bess_expansion_ramp_state_t *ramp, iems_bess_expansion_overload_state_t *overload,
    bool active, double cfg_target_kw, double max_load_limit_kw, bool pile_power_stable,
    double grid_kw, double pcs_max_kw, double pcs_output_kw, int64_t now_s,
    double *out_expansion_power_kw, bool *out_config_error) {
    (void)ramp;
    (void)overload;
    (void)active;
    (void)cfg_target_kw;
    (void)max_load_limit_kw;
    (void)pile_power_stable;
    (void)grid_kw;
    (void)pcs_max_kw;
    (void)pcs_output_kw;
    (void)now_s;
    if (out_expansion_power_kw != NULL) *out_expansion_power_kw = 0.0;
    if (out_config_error != NULL) *out_config_error = false;
    return IEMS_BESS_EXPANSION_BAD_CONFIG;
}
