/**
 * @file iems_bess_expansion_power.c
 * @brief P5-03c: pure BESS expansion power steps.
 *
 * See the header for the rules and the v3 reference.
 */

#include "iems_bess_expansion_power.h"

#include <math.h>
#include <stddef.h>

#define MIN_TARGET_POWER_KW 3.0
#define INITIAL_PERCENT 0.5
#define STEP_PERCENT 0.05
#define MIN_STEP_SIZE_KW 0.5
#define RAMP_DEADBAND_KW 0.1

#define OVERLOAD_WINDOW 10
#define OVERLOAD_TIMEOUT_S 10
#define ANTI_REFLUX_LIMIT 6

#define EXPANSION_TARGET_MARGIN_KW 3.0 /* v3:487, TargetMaxValue = target + 3 */
#define EXPANSION_FILTER_KW 1.0        /* v3:488 */

iems_bess_expansion_status_t iems_bess_expansion_target_step(
    iems_bess_expansion_ramp_state_t *st, double cfg_target_kw, double max_load_limit_kw,
    bool pile_power_stable, double *out_target_kw, bool *out_config_error) {
    if (out_target_kw != NULL) *out_target_kw = 0.0;
    if (out_config_error != NULL) *out_config_error = false;
    if (st == NULL || out_target_kw == NULL || out_config_error == NULL ||
        !isfinite(cfg_target_kw) || !isfinite(max_load_limit_kw)) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }

    /* v3:92,97-98: eff uses the pre-floor value; cfg and lim are floored. */
    const double cfg = fmax(cfg_target_kw, 0.0);
    const double lim = fmax(max_load_limit_kw, 0.0);
    const double eff = (cfg_target_kw < MIN_TARGET_POWER_KW) ? MIN_TARGET_POWER_KW : cfg_target_kw;

    double ratio;
    bool config_error;
    if (lim > cfg) {
        ratio = (lim - cfg) / lim;
        config_error = false;
    } else {
        ratio = 1.0;
        config_error = true;
    }
    *out_config_error = config_error;

    const bool change_en = ratio < INITIAL_PERCENT; /* v3:108, strict */
    if (!change_en) {
        st->current_output_kw = fmin(cfg, lim); /* v3:112, base untouched */
        *out_target_kw = st->current_output_kw;
        return IEMS_BESS_EXPANSION_OK;
    }

    if (fabs(eff - st->base_target_kw) > RAMP_DEADBAND_KW) { /* v3:117, strict */
        st->base_target_kw = eff;
    }
    if (!pile_power_stable) {
        /* v3:121-130 assigns base / 2 twice after a target move; once is
         * enough, and every unstable tick repins it. */
        st->current_output_kw = st->base_target_kw * INITIAL_PERCENT;
    } else {
        const double step_size = fmax(st->base_target_kw * STEP_PERCENT, MIN_STEP_SIZE_KW);
        if (st->current_output_kw < st->base_target_kw - RAMP_DEADBAND_KW) { /* v3:134 */
            st->current_output_kw += step_size;
            if (st->current_output_kw > st->base_target_kw) {
                st->current_output_kw = st->base_target_kw;
            }
        }
    }

    *out_target_kw = st->current_output_kw;
    return IEMS_BESS_EXPANSION_OK;
}

iems_bess_expansion_status_t iems_bess_expansion_overload_step(
    iems_bess_expansion_overload_state_t *st, double grid_kw, double target_max_kw,
    double filter_kw, double pcs_max_kw, double pcs_min_kw, double pcs_output_kw,
    double target_kw, bool reset, int64_t now_s, double *out_pcs_power_kw) {
    if (out_pcs_power_kw != NULL) *out_pcs_power_kw = 0.0;
    if (st == NULL || out_pcs_power_kw == NULL || !isfinite(grid_kw) ||
        !isfinite(target_max_kw) || !isfinite(filter_kw) || !isfinite(pcs_max_kw) ||
        !isfinite(pcs_min_kw) || !isfinite(pcs_output_kw) || !isfinite(target_kw)) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }

    if (reset) { /* v3:158-169, delay_cnt/pcs_output_last/time_new stay */
        for (int i = 0; i < OVERLOAD_WINDOW; i++) st->arr[i] = 0.0;
        st->cnt = 0;
        st->max_kw = 0.0;
        st->pcs_power_kw = 0.0;
        st->anti_exceed_en = false;
        st->anti_reflux_cnt = 0;
    }

    /* v3:171-172 clamps above max first, then below min. */
    if (st->pcs_power_kw > pcs_max_kw) st->pcs_power_kw = pcs_max_kw;
    if (st->pcs_power_kw < pcs_min_kw) st->pcs_power_kw = pcs_min_kw;

    const bool enter =
        grid_kw != st->arr[st->cnt] || now_s - st->time_new_s > OVERLOAD_TIMEOUT_S ||
        (grid_kw < target_max_kw && grid_kw >= target_kw && st->anti_exceed_en);

    if (enter) {
        const bool en_over_time = now_s - st->time_new_s > OVERLOAD_TIMEOUT_S;
        if (en_over_time) { /* v3:179-182, ahead of the diff check */
            for (int i = 0; i < OVERLOAD_WINDOW; i++) st->arr[i] = grid_kw;
        }
        if (grid_kw != st->arr[st->cnt]) { /* the overwrite makes this false on timeout */
            st->time_new_s = now_s;
            st->delay_cnt = 0;
        }
        if (++st->cnt >= OVERLOAD_WINDOW) st->cnt = 0;

        double arr_max = grid_kw;
        st->arr[st->cnt] = grid_kw;

        int cnt_max = 0;
        int cnt_min = 0;
        for (int i = 0; i < OVERLOAD_WINDOW; i++) {
            if (grid_kw > target_max_kw || st->anti_exceed_en) st->arr[i] = grid_kw;
            if (arr_max < st->arr[i]) arr_max = st->arr[i];
            if (st->arr[i] > st->max_kw ||
                (st->arr[i] < target_max_kw && st->arr[i] > target_kw)) {
                cnt_max++;
            } else if (st->arr[i] < st->max_kw) {
                cnt_min++;
            }
        }

        if (st->anti_exceed_en) { /* v3:222-226 */
            st->anti_exceed_en = false;
            st->anti_reflux_cnt = 1;
        }

        bool early = false;
        if (st->anti_reflux_cnt != 0 &&
            (grid_kw < target_max_kw || st->pcs_output_last_kw == pcs_output_kw)) {
            st->anti_reflux_cnt++;
            if (st->anti_reflux_cnt < ANTI_REFLUX_LIMIT) {
                early = true; /* v3's goto END skips the last update */
            } else {
                st->anti_reflux_cnt = 0;
            }
        }

        if (!early) {
            if (st->arr[st->cnt] > target_max_kw) { /* v3:241-248 */
                st->time_new_s = now_s;
                st->pcs_power_kw = arr_max - target_kw + pcs_output_kw;
                st->max_kw = arr_max;
                st->anti_exceed_en = true;
            } else if (cnt_max >= 3 || cnt_min == OVERLOAD_WINDOW || en_over_time) { /* v3:249 */
                st->time_new_s = now_s;
                if (pcs_output_kw < st->pcs_power_kw + filter_kw &&
                    pcs_output_kw > st->pcs_power_kw - filter_kw && grid_kw <= target_kw) {
                    pcs_output_kw = st->pcs_power_kw; /* local rewrite, v3:253-255 */
                }
                st->pcs_power_kw = arr_max - target_kw + pcs_output_kw;
                st->max_kw = arr_max;
                if (st->max_kw > target_kw) st->anti_exceed_en = true;
            }
            st->pcs_output_last_kw = pcs_output_kw; /* v3:278 */
        }
    }

    /* v3:281-287, also on the early-return path. */
    if (st->pcs_power_kw > 0.0 && st->pcs_power_kw > pcs_max_kw) {
        st->pcs_power_kw = pcs_max_kw;
    }
    if (st->pcs_power_kw < 0.0 && st->pcs_power_kw < pcs_min_kw) {
        st->pcs_power_kw = pcs_min_kw;
    }
    *out_pcs_power_kw = st->pcs_power_kw;
    return IEMS_BESS_EXPANSION_OK;
}

iems_bess_expansion_status_t iems_bess_expansion_power_step(
    iems_bess_expansion_ramp_state_t *ramp, iems_bess_expansion_overload_state_t *overload,
    bool active, double cfg_target_kw, double max_load_limit_kw, bool pile_power_stable,
    double grid_kw, double pcs_max_kw, double pcs_output_kw, int64_t now_s,
    double *out_expansion_power_kw, bool *out_config_error) {
    if (out_expansion_power_kw != NULL) *out_expansion_power_kw = 0.0;
    if (out_config_error != NULL) *out_config_error = false;
    if (ramp == NULL || overload == NULL || out_expansion_power_kw == NULL ||
        out_config_error == NULL || !isfinite(cfg_target_kw) || !isfinite(max_load_limit_kw) ||
        !isfinite(grid_kw) || !isfinite(pcs_max_kw) || !isfinite(pcs_output_kw)) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }
    if (!active) return IEMS_BESS_EXPANSION_OK; /* v3:484, states stay untouched */

    double target_kw = 0.0;
    iems_bess_expansion_status_t status = iems_bess_expansion_target_step(
        ramp, cfg_target_kw, max_load_limit_kw, pile_power_stable, &target_kw, out_config_error);
    if (status != IEMS_BESS_EXPANSION_OK) return status;

    double pcs_power_kw = 0.0;
    status = iems_bess_expansion_overload_step(
        overload, grid_kw, target_kw + EXPANSION_TARGET_MARGIN_KW, EXPANSION_FILTER_KW, pcs_max_kw,
        0.0, pcs_output_kw, target_kw, false, now_s, &pcs_power_kw);
    if (status != IEMS_BESS_EXPANSION_OK) return status;

    *out_expansion_power_kw = fmax(pcs_power_kw, 0.0); /* v3:489 */
    return IEMS_BESS_EXPANSION_OK;
}
