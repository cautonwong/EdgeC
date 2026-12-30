/**
 * @file iems_bms_cluster_engine.c
 * @brief Production Commercial BMS Multi-Rack Cluster Aggregation & Thermal Runaway Safety Engine
 * Implementation
 */

#include "iems_bms_cluster_engine.h"

#include <math.h>
#include <string.h>

static bool _field_valid(uint32_t mask, uint32_t bit) {
    return (mask & bit) != 0u;
}

static bool _field_finite(uint32_t mask, uint32_t bit, double value) {
    return !_field_valid(mask, bit) || isfinite(value);
}

void iems_bms_cluster_init(iems_bms_cluster_engine_t* engine) {
    if (!engine) return;
    memset(engine, 0, sizeof(iems_bms_cluster_engine_t));
}

int iems_bms_update_rack_ex(iems_bms_cluster_engine_t* engine, uint8_t rack_id, const char* sn,
                            const iems_bms_rack_telemetry_t* telemetry) {
    if (!engine || rack_id == 0 || rack_id > IEMS_MAX_BMS_RACKS || !telemetry) return -1;

    const uint32_t mask = telemetry->valid_mask & BMS_RACK_FIELD_ALL;
    uint8_t idx = rack_id - 1;
    iems_bms_rack_t* r = &engine->racks[idx];
    r->rack_id = rack_id;
    if (sn) {
        strncpy(r->rack_sn, sn, sizeof(r->rack_sn) - 1);
        r->rack_sn[sizeof(r->rack_sn) - 1] = '\0';
    }
    r->is_online = true;
    r->valid_fields = mask;
    r->total_voltage_v = _field_valid(mask, BMS_RACK_FIELD_VOLTAGE) ? telemetry->u_v : 0.0;
    r->current_a = _field_valid(mask, BMS_RACK_FIELD_CURRENT) ? telemetry->i_a : 0.0;
    r->soc_pct = _field_valid(mask, BMS_RACK_FIELD_SOC) ? telemetry->soc : 0.0;
    r->soh_pct = _field_valid(mask, BMS_RACK_FIELD_SOH) ? telemetry->soh : 0.0;
    r->cell_v_max_v = _field_valid(mask, BMS_RACK_FIELD_CELL_VMAX) ? telemetry->v_max : 0.0;
    r->cell_v_min_v = _field_valid(mask, BMS_RACK_FIELD_CELL_VMIN) ? telemetry->v_min : 0.0;
    r->cell_t_max_c = _field_valid(mask, BMS_RACK_FIELD_TEMP_MAX) ? telemetry->t_max : 0.0;
    r->cell_t_min_c = _field_valid(mask, BMS_RACK_FIELD_TEMP_MIN) ? telemetry->t_min : 0.0;
    r->temp_rate_c_per_min = _field_valid(mask, BMS_RACK_FIELD_DT_RATE) ? telemetry->dt_rate : 0.0;
    const double r_iso = _field_valid(mask, BMS_RACK_FIELD_R_ISO) ? telemetry->r_iso : 0.0;
    r->pos_insulation_kohm = r_iso;
    r->neg_insulation_kohm = r_iso;

    /* Fail-safe validation: a supplied non-finite value (or an out-of-range
     * SOC) is never "no alarm"; it is the highest alarm and invalid sample. */
    bool nonfinite = !_field_finite(mask, BMS_RACK_FIELD_VOLTAGE, telemetry->u_v) ||
                     !_field_finite(mask, BMS_RACK_FIELD_CURRENT, telemetry->i_a) ||
                     !_field_finite(mask, BMS_RACK_FIELD_SOC, telemetry->soc) ||
                     !_field_finite(mask, BMS_RACK_FIELD_SOH, telemetry->soh) ||
                     !_field_finite(mask, BMS_RACK_FIELD_CELL_VMAX, telemetry->v_max) ||
                     !_field_finite(mask, BMS_RACK_FIELD_CELL_VMIN, telemetry->v_min) ||
                     !_field_finite(mask, BMS_RACK_FIELD_TEMP_MAX, telemetry->t_max) ||
                     !_field_finite(mask, BMS_RACK_FIELD_TEMP_MIN, telemetry->t_min) ||
                     !_field_finite(mask, BMS_RACK_FIELD_DT_RATE, telemetry->dt_rate) ||
                     !_field_finite(mask, BMS_RACK_FIELD_R_ISO, telemetry->r_iso);
    if (!nonfinite && _field_valid(mask, BMS_RACK_FIELD_SOC) &&
        (telemetry->soc < 0.0 || telemetry->soc > 100.0)) {
        nonfinite = true;
    }
    r->sample_valid = !nonfinite;
    if (nonfinite) {
        r->is_balancing_active = false;
        r->alarm_level = BMS_ALARM_LEVEL_3;
        if (rack_id > engine->rack_count) engine->rack_count = rack_id;
        return 0;
    }

    const bool has_vmax = _field_valid(mask, BMS_RACK_FIELD_CELL_VMAX);
    const bool has_vmin = _field_valid(mask, BMS_RACK_FIELD_CELL_VMIN);
    const bool has_tmax = _field_valid(mask, BMS_RACK_FIELD_TEMP_MAX);
    const bool has_tmin = _field_valid(mask, BMS_RACK_FIELD_TEMP_MIN);
    const bool has_dt = _field_valid(mask, BMS_RACK_FIELD_DT_RATE);
    const bool has_iso = _field_valid(mask, BMS_RACK_FIELD_R_ISO);

    // 1. Cell unbalance check: Delta_V > 50mV (0.050 V) triggers balancing.
    const double cell_diff_v = (has_vmax && has_vmin) ? (telemetry->v_max - telemetry->v_min) : 0.0;
    r->is_balancing_active = has_vmax && has_vmin && (cell_diff_v > 0.050);

    // 2. Rack Alarm Level. Only measured fields participate.
    if ((has_tmax && telemetry->t_max > 55.0) || (has_dt && telemetry->dt_rate > 1.0) ||
        (has_iso && telemetry->r_iso < 50.0)) {
        r->alarm_level = BMS_ALARM_LEVEL_3;  // Thermal runaway / severe insulation fault
    } else if ((has_tmax && telemetry->t_max > 45.0) ||
               (has_vmax && has_vmin && cell_diff_v > 0.100)) {
        r->alarm_level = BMS_ALARM_LEVEL_2;
    } else if (has_vmax && has_vmin && cell_diff_v > 0.050) {
        r->alarm_level = BMS_ALARM_LEVEL_1;
    } else {
        r->alarm_level = BMS_ALARM_NONE;
    }
    (void)has_tmin;

    if (rack_id > engine->rack_count) {
        engine->rack_count = rack_id;
    }

    return 0;
}

int iems_bms_update_rack(iems_bms_cluster_engine_t* engine, uint8_t rack_id, const char* sn,
                         double u_v, double i_a, double soc, double soh, double v_max, double v_min,
                         double t_max, double t_min, double dt_rate, double r_iso) {
    const iems_bms_rack_telemetry_t telemetry = {
        .valid_mask = BMS_RACK_FIELD_ALL,
        .u_v = u_v,
        .i_a = i_a,
        .soc = soc,
        .soh = soh,
        .v_max = v_max,
        .v_min = v_min,
        .t_max = t_max,
        .t_min = t_min,
        .dt_rate = dt_rate,
        .r_iso = r_iso,
    };
    return iems_bms_update_rack_ex(engine, rack_id, sn, &telemetry);
}

int iems_bms_evaluate_cluster_safety(iems_bms_cluster_engine_t* engine) {
    if (!engine) return -1;

    double sum_v = 0.0;
    double sum_i = 0.0;
    double sum_soc = 0.0;
    double sum_soh = 0.0;
    double min_rack_v = 0.0;
    double max_rack_v = 0.0;
    uint32_t v_count = 0;
    uint32_t soc_count = 0;
    uint32_t soh_count = 0;
    bool have_cell_vmax = false;
    bool have_cell_vmin = false;
    bool have_cell_tmax = false;

    /* Every aggregate output is recomputed from scratch each evaluation.
     * When all racks go offline the outputs are cleared instead of keeping
     * the previous cycle's values. */
    engine->sys_total_voltage_v = 0.0;
    engine->sys_total_current_a = 0.0;
    engine->sys_total_power_kw = 0.0;
    engine->sys_avg_soc_pct = 0.0;
    engine->sys_avg_soh_pct = 0.0;
    engine->sys_max_cell_v = 0.0;
    engine->sys_min_cell_v = 0.0;
    engine->sys_max_cell_t = 0.0;
    engine->sys_max_cell_temp_diff = 0.0;
    engine->active_rack_count = 0;
    engine->is_circulating_risk = false;
    engine->is_emergency_trip = false;
    if (engine->rack_count == 0) return -1;

    for (uint8_t i = 0; i < engine->rack_count; i++) {
        iems_bms_rack_t* r = &engine->racks[i];
        if (!r->is_online) continue;
        /* An invalid sample (non-finite or out-of-range SOC/etc) is the
         * highest alarm, but its fields must not enter any aggregate mean or
         * active-rack count: otherwise 150% or NaN poisons sys_avg_soc_pct. */
        if (!r->sample_valid) {
            engine->is_emergency_trip = true;
            continue;
        }

        engine->active_rack_count++;
        const uint32_t fields = r->valid_fields;

        if (_field_valid(fields, BMS_RACK_FIELD_VOLTAGE) && isfinite(r->total_voltage_v)) {
            sum_v += r->total_voltage_v;
            if (v_count == 0 || r->total_voltage_v > max_rack_v) max_rack_v = r->total_voltage_v;
            if (v_count == 0 || r->total_voltage_v < min_rack_v) min_rack_v = r->total_voltage_v;
            v_count++;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_CURRENT) && isfinite(r->current_a)) {
            sum_i += r->current_a;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_SOC) && isfinite(r->soc_pct)) {
            sum_soc += r->soc_pct;
            soc_count++;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_SOH) && isfinite(r->soh_pct)) {
            sum_soh += r->soh_pct;
            soh_count++;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_CELL_VMAX) && isfinite(r->cell_v_max_v)) {
            if (!have_cell_vmax || r->cell_v_max_v > engine->sys_max_cell_v) {
                engine->sys_max_cell_v = r->cell_v_max_v;
            }
            have_cell_vmax = true;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_CELL_VMIN) && isfinite(r->cell_v_min_v)) {
            if (!have_cell_vmin || r->cell_v_min_v < engine->sys_min_cell_v) {
                engine->sys_min_cell_v = r->cell_v_min_v;
            }
            have_cell_vmin = true;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_TEMP_MAX) && isfinite(r->cell_t_max_c)) {
            if (!have_cell_tmax || r->cell_t_max_c > engine->sys_max_cell_t) {
                engine->sys_max_cell_t = r->cell_t_max_c;
            }
            have_cell_tmax = true;
        }
        if (_field_valid(fields, BMS_RACK_FIELD_TEMP_MAX) &&
            _field_valid(fields, BMS_RACK_FIELD_TEMP_MIN) && isfinite(r->cell_t_max_c) &&
            isfinite(r->cell_t_min_c)) {
            double temp_diff = r->cell_t_max_c - r->cell_t_min_c;
            if (temp_diff > engine->sys_max_cell_temp_diff) {
                engine->sys_max_cell_temp_diff = temp_diff;
            }
        }

        // Check if any rack has Level 3 emergency
        if (r->alarm_level == BMS_ALARM_LEVEL_3) {
            engine->is_emergency_trip = true;
        }
    }

    if (engine->active_rack_count > 0) {
        if (v_count > 0) engine->sys_total_voltage_v = sum_v / (double)v_count;
        engine->sys_total_current_a = sum_i;
        engine->sys_total_power_kw =
            (engine->sys_total_voltage_v * engine->sys_total_current_a) / 1000.0;
        if (soc_count > 0) engine->sys_avg_soc_pct = sum_soc / (double)soc_count;
        if (soh_count > 0) engine->sys_avg_soh_pct = sum_soh / (double)soh_count;

        // Check circulating current risk: delta_V between parallel racks > 10.0 V
        engine->is_circulating_risk =
            (v_count > 1 && (max_rack_v - min_rack_v) > 10.0);
    }

    (void)have_cell_vmax;
    (void)have_cell_vmin;
    (void)have_cell_tmax;
    return 0;
}
