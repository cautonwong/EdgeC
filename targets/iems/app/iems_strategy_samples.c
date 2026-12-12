/**
 * @file iems_strategy_samples.c
 * @brief P5-03b c10a-s1: sample validation and strategy tick construction.
 *
 * See the header for the validation set and the load formula.
 */

#include "iems_strategy_samples.h"

#include <math.h>
#include <string.h>

#include "pipe_msg.h"

static double scaled(const iems_sample_channel_t *channel, double value) {
    return (channel->invert ? -1.0 : 1.0) * value * channel->scale;
}

static double clamp_unit(double value) {
    if (value > 1.0) return 1.0;
    if (value < -1.0) return -1.0;
    return value;
}

static bool raw_valid(const iems_sample_channel_t *channel, const iems_sample_raw_t *sample,
                      uint64_t now_ms, uint64_t max_age_ms) {
    return sample->rc == 0 && sample->type == (uint8_t)PIPEMSG_TYPE_SCALAR &&
           sample->tag_id == channel->tag_id && sample->quality == 0u && sample->ts_ms != 0u &&
           sample->ts_ms <= now_ms && now_ms - sample->ts_ms <= max_age_ms &&
           isfinite(sample->value);
}

iems_samples_status_t iems_samples_build(const iems_sample_cfg_t *cfg,
                                         const iems_sample_raw_t raw[6], uint64_t now_ms,
                                         uint16_t minute_of_day, bool all_online,
                                         bool any_pcs_online, double p_ev_kw,
                                         iems_strategy_host_tick_t *out) {
    if (cfg == NULL || raw == NULL || out == NULL) {
        return IEMS_SAMPLES_INVALID;
    }
    if (now_ms == 0u || (minute_of_day > 1439u && minute_of_day != UINT16_MAX)) {
        return IEMS_SAMPLES_INVALID;
    }
    if (cfg->max_age_ms == 0u) {
        return IEMS_SAMPLES_INVALID;
    }
    if (!isfinite(p_ev_kw) || p_ev_kw < 0.0) {
        return IEMS_SAMPLES_INVALID;
    }

    const iems_sample_channel_t *const channels[6] = {
        &cfg->grid_power, &cfg->pv_power, &cfg->battery_power,
        &cfg->battery_soc, &cfg->grid_reactive_power, &cfg->grid_apparent_power};
    for (size_t i = 0; i < 6u; ++i) {
        if (channels[i]->tag_id == 0u ||
            !raw_valid(channels[i], &raw[i], now_ms, cfg->max_age_ms)) {
            return IEMS_SAMPLES_INVALID;
        }
    }

    const double grid_kw = scaled(&cfg->grid_power, raw[0].value);
    const double pv_kw = scaled(&cfg->pv_power, raw[1].value);
    const double battery_kw = scaled(&cfg->battery_power, raw[2].value);
    const double grid_q_kvar = scaled(&cfg->grid_reactive_power, raw[4].value);
    const double grid_s_kva = scaled(&cfg->grid_apparent_power, raw[5].value);
    const double grid_pf = grid_s_kva > 0.0 ? clamp_unit(grid_kw / grid_s_kva) : 0.0;

    out->now_ms = now_ms;
    out->minute_of_day = minute_of_day;
    out->p_grid_kw = grid_kw;
    out->p_pv_kw = pv_kw;
    out->p_load_kw = grid_kw + pv_kw + battery_kw - p_ev_kw;
    out->p_ev_kw = p_ev_kw;
    out->soc_pct = scaled(&cfg->battery_soc, raw[3].value);
    out->grid_q_kvar = grid_q_kvar;
    out->grid_pf = grid_pf;
    out->grid_s_kva = grid_s_kva;
    /* Fail-closed validation covers all six channels, so a built tick always
     * has fresh grid P/q/s. The flag is derived, never caller-supplied. */
    out->grid_online = true;
    out->all_online = all_online;
    out->any_pcs_online = any_pcs_online;
    /* build() has no PCS roster; iems_samples_add_reactive() fills these when
     * the caller has one. Without it they stay fail-closed at zero. */
    out->q_avail_kvar = 0.0;
    out->pf_units = NULL;
    out->pf_out_units = NULL;
    out->pf_unit_count = 0u;
    out->ev_bess_active = false;
    out->ev_grid_power_stable = false;
    out->ev_max_grid_kw = 0.0;
    return IEMS_SAMPLES_OK;
}

iems_samples_status_t iems_samples_add_reactive(const iems_pcs_reading_t *pcs,
                                                iems_pf_alloc_unit_t *units,
                                                iems_pf_alloc_out_t *out_units, size_t cap,
                                                iems_strategy_host_tick_t *tick) {
    if (tick == NULL) return IEMS_SAMPLES_INVALID;
    if (pcs == NULL || pcs->count == 0u) {
        tick->q_avail_kvar = 0.0;
        tick->pf_units = NULL;
        tick->pf_out_units = NULL;
        tick->pf_unit_count = 0u;
        return IEMS_SAMPLES_OK;
    }
    if (pcs->count > IEMS_EV_INPUT_MAX_PCS || pcs->count > cap || units == NULL ||
        out_units == NULL) {
        return IEMS_SAMPLES_INVALID;
    }

    double q_avail_kvar = 0.0;
    for (size_t i = 0; i < pcs->count; ++i) {
        const iems_pcs_snapshot_t *row = &pcs->pcs[i];
        iems_pf_alloc_unit_t unit = {
            /* v3 :324: scale <= 0 reads as 1. */
            .weight = (isfinite(row->weight) && row->weight > 0.0) ? row->weight : 1.0,
            .eligible = false,
        };
        /* v3 :271-281: only an online PCS contributes; p_cur is |p|. A row
         * without a finite positive rating has no defined capacity. */
        if (row->valid && row->online && isfinite(row->p_kw) && isfinite(row->p_max_kw) &&
            row->p_max_kw > 0.0) {
            unit.p_max_kw = row->p_max_kw;
            unit.p_cur_kw = fabs(row->p_kw);
            unit.eligible = true;
            if (unit.p_max_kw > unit.p_cur_kw) {
                q_avail_kvar +=
                    sqrt(unit.p_max_kw * unit.p_max_kw - unit.p_cur_kw * unit.p_cur_kw);
            }
        }
        units[i] = unit;
        out_units[i] = (iems_pf_alloc_out_t){0};
    }
    tick->q_avail_kvar = q_avail_kvar;
    tick->pf_units = units;
    tick->pf_out_units = out_units;
    tick->pf_unit_count = pcs->count;
    return IEMS_SAMPLES_OK;
}

iems_samples_status_t iems_samples_read(const iems_sample_read_port_t *port,
                                        const iems_sample_cfg_t *cfg,
                                        iems_sample_raw_t out_raw[6]) {
    if (port == NULL || port->read == NULL || cfg == NULL || out_raw == NULL) {
        return IEMS_SAMPLES_INVALID;
    }
    memset(out_raw, 0, 6u * sizeof out_raw[0]);
    const uint32_t tag_ids[6] = {
        cfg->grid_power.tag_id, cfg->pv_power.tag_id, cfg->battery_power.tag_id,
        cfg->battery_soc.tag_id, cfg->grid_reactive_power.tag_id,
        cfg->grid_apparent_power.tag_id};
    for (size_t i = 0; i < 6u; ++i) {
        const int rc = port->read(port->ctx, tag_ids[i], &out_raw[i]);
        out_raw[i].rc = rc;
        if (rc != 0) {
            return IEMS_SAMPLES_INVALID;
        }
    }
    return IEMS_SAMPLES_OK;
}
