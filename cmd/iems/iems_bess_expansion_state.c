/**
 * @file iems_bess_expansion_state.c
 * @brief P5-03c: pure BESS expansion activation state machine.
 *
 * See the header for the rules and the v3 reference.
 */

#include "iems_bess_expansion_state.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define PCS_IDLE_BAND_KW 0.5
#define MODE_STABLE_MS 2000u
#define ENTER_DELAY_MS 2000u
#define EXIT_DELAY_MS 30000u

static iems_bess_mode_t classify(double pcs_power_kw) {
    if (pcs_power_kw < -PCS_IDLE_BAND_KW) return IEMS_BESS_MODE_CHARGING;
    if (pcs_power_kw > PCS_IDLE_BAND_KW) return IEMS_BESS_MODE_DISCHARGING;
    return IEMS_BESS_MODE_IDLE;
}

iems_bess_expansion_status_t iems_bess_expansion_step(iems_bess_expansion_state_t *st,
                                                      const iems_bess_expansion_in_t *in,
                                                      iems_bess_expansion_out_t *out) {
    if (out == NULL) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }
    out->active = false;
    out->mode = IEMS_BESS_MODE_IDLE;

    if (st == NULL || in == NULL || !isfinite(in->grid_power_kw) || !isfinite(in->pcs_power_kw) ||
        !isfinite(in->target_kw) || !isfinite(in->end_kw)) {
        return IEMS_BESS_EXPANSION_BAD_CONFIG;
    }

    if (!in->enable) {
        memset(st, 0, sizeof(*st));
        return IEMS_BESS_EXPANSION_OK;
    }

    /* v3:422-425 promotes discharge before the switch reads active. */
    if (in->pcs_power_kw > PCS_IDLE_BAND_KW && !st->active) {
        st->active = true;
    }

    const iems_bess_mode_t new_mode = classify(in->pcs_power_kw);
    if (new_mode != st->pending_mode) {
        st->pending_mode = new_mode;
        st->mode_trigger_ms = in->now_ms;
    }
    if (st->mode != st->pending_mode && in->now_ms >= st->mode_trigger_ms &&
        in->now_ms - st->mode_trigger_ms >= MODE_STABLE_MS) {
        st->mode = st->pending_mode;
    }

    /* v3:429 reads active once, so the 2 s entry arm does not fall into the
     * exit arm in the same call; a discharge promotion above already counts. */
    const bool switch_active = st->active;
    if (!switch_active) {
        if (fabs(in->grid_power_kw) >= in->target_kw && st->mode != IEMS_BESS_MODE_CHARGING) {
            if (!st->trigger) {
                st->trigger = true;
                st->trigger_ms = in->now_ms;
            }
            if (in->now_ms >= st->trigger_ms && in->now_ms - st->trigger_ms >= ENTER_DELAY_MS) {
                st->active = true;
                st->trigger = false;
            }
        } else {
            st->trigger = false;
        }
    } else {
        /* v3:457 keys the exit on the raw sample; the entry arm above keeps
         * the stabilized mode (v3:433). */
        if (in->grid_power_kw < in->end_kw && fabs(in->pcs_power_kw) <= PCS_IDLE_BAND_KW) {
            if (!st->trigger) {
                st->trigger = true;
                st->trigger_ms = in->now_ms;
            }
            if (in->now_ms >= st->trigger_ms && in->now_ms - st->trigger_ms >= EXIT_DELAY_MS) {
                st->active = false;
                st->trigger = false;
            }
        } else {
            st->trigger = false;
        }
    }

    out->active = st->active;
    out->mode = st->mode;
    return IEMS_BESS_EXPANSION_OK;
}
