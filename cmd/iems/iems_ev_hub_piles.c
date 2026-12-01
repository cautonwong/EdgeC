/**
 * @file iems_ev_hub_piles.c
 * @brief P5-03c: pure per-pile assembly for the EV hub run input.
 *
 * Migrates the per-pile assembly of v3 src/ems/evhub_management.c:598-699. See
 * the header for the rules, present-flag semantics and deviations.
 */

#include "iems_ev_hub_piles.h"

#include <math.h>

static double rated_for(const iems_ev_hub_pile_in_t *in) {
    if (in->charger_type > 1000) {
        switch (in->charger_type) {
            case 1160:
                return 160.0;
            case 1240:
            case 2240:
                return 240.0;
            default:
                return 160.0;
        }
    }
    if (in->charger_type == 6) return in->rated_present ? in->rated_power_kw : 0.0;
    if (in->charger_type > 0) return 60.0;
    return 0.0;
}

static int32_t decode_adjust(int32_t raw) {
    const int32_t high = (int32_t)(((uint32_t)raw >> 8) & 0xFFu) - 128;
    const int32_t low = (int32_t)((uint32_t)raw & 0xFFu);
    return high * low;
}

static double offline_power_for(const iems_ev_hub_pile_in_t *in) {
    if (!in->offline_power_present) return 0.0;
    return in->offline_power_kw > 0.0 ? in->offline_power_kw : 0.0;
}

/* Validation follows the run read path (iems_ev_run.h): a non-enumerated slot
 * is never read, an offline slot only offline_power, an online slot real,
 * rated for type 6, min, set and both times. */
static bool pile_input_ok(const iems_ev_hub_pile_in_t *in) {
    if (!in->enumerated) return true;

    const bool online_eff = in->read_ok && in->online;
    if (!online_eff) {
        return !in->offline_power_present ||
               (isfinite(in->offline_power_kw) && in->offline_power_kw >= 0.0);
    }

    if (!isfinite(in->real_power_kw)) return false;
    if (in->charger_type == 6 && in->rated_present &&
        (!isfinite(in->rated_power_kw) || in->rated_power_kw < 0.0)) {
        return false;
    }
    if (in->min_present && (!isfinite(in->min_set_power_kw) || in->min_set_power_kw < 0.0)) {
        return false;
    }
    if (in->set_power_present && !isfinite(in->set_power_kw)) return false;
    return in->charge_min_a >= 0 && in->charge_sec_a >= 0 && in->charge_min_b >= 0 &&
           in->charge_sec_b >= 0;
}

static void fill_pile(const iems_ev_hub_pile_in_t *in, iems_ev_run_pile_t *out) {
    *out = (iems_ev_run_pile_t){0};
    if (!in->enumerated) return;

    const bool online_eff = in->read_ok && in->online;
    out->valid = true;
    out->offline = !online_eff;
    out->offline_power_kw = offline_power_for(in);
    if (!online_eff) return;

    out->rated_kw = rated_for(in);
    double min_kw = in->min_present ? in->min_set_power_kw : 1.0;
    if (min_kw < 1.0) min_kw = 1.0;
    out->min_kw = min_kw;
    out->need_kw = (in->set_power_present ? in->set_power_kw : 0.0) +
                   (double)decode_adjust(in->power_adjust_raw);
    out->real_power_kw = in->real_power_kw;
    out->charge_time_a_s = (int64_t)in->charge_min_a * 60 + in->charge_sec_a;
    out->charge_time_b_s = (int64_t)in->charge_min_b * 60 + in->charge_sec_b;
}

iems_ev_hub_piles_status_t iems_ev_hub_piles_build(const iems_ev_hub_piles_io_t *io) {
    if (io == NULL) return IEMS_EV_HUB_PILES_BAD_CONFIG;

    const size_t count = io->count;
    bool bad =
        count > IEMS_EV_RUN_MAX_PILES || (count > 0 && (io->piles == NULL || io->out == NULL));
    for (size_t i = 0; !bad && i < count; i++) {
        if (!pile_input_ok(&io->piles[i])) bad = true;
    }

    if (bad) {
        if (io->out != NULL) {
            /* A caller with a count above the cap may have sized by the cap;
             * never write past the module's own limit while rejecting. */
            const size_t zero_count = count < IEMS_EV_RUN_MAX_PILES ? count : IEMS_EV_RUN_MAX_PILES;
            for (size_t i = 0; i < zero_count; i++) io->out[i] = (iems_ev_run_pile_t){0};
        }
        return IEMS_EV_HUB_PILES_BAD_CONFIG;
    }

    for (size_t i = 0; i < count; i++) fill_pile(&io->piles[i], &io->out[i]);
    return IEMS_EV_HUB_PILES_OK;
}
