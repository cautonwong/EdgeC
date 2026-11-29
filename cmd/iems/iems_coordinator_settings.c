/**
 * @file iems_coordinator_settings.c
 * @brief P5-03b/c3: pure mapping of typed EMS TOU settings to coordinator periods.
 */

#include "iems_coordinator_settings.h"

#include <stdarg.h>
#include <stdio.h>

#include "edge_log.h"

static void write_err(char *err, size_t err_size, const char *fmt, ...) {
    if (!err || err_size == 0u) return;
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(err, err_size, fmt, args);
    va_end(args);
}

/* v3 jsonct.c:572-628: 24:00 is a legal end only; a start must be a real
 * minute of the day and seconds of the day cannot be negative. */
static bool tou_time_valid(const iems_ems_tou_t *tou) {
    return tou->StHour >= 0 && tou->StHour <= 23 && tou->StMin >= 0 && tou->StMin <= 59 &&
           tou->EnHour >= 0 && tou->EnHour <= 24 && tou->EnMin >= 0 && tou->EnMin <= 59 &&
           (tou->EnHour != 24 || tou->EnMin == 0);
}

int iems_coordinator_plan_from_ems(const iems_ems_settings_t *ems, iems_td_period_t *periods,
                                   size_t cap, size_t *count, char *err, size_t err_size) {
    if (err && err_size > 0u) err[0] = '\0';
    if (!count) {
        write_err(err, err_size, "count is NULL");
        return -1;
    }
    *count = 0;

    if (!ems || !periods) {
        write_err(err, err_size, "%s is NULL", !ems ? "ems" : "periods");
        return -1;
    }
    if (cap == 0u) {
        write_err(err, err_size, "cap is 0");
        return -1;
    }
    if (ems->tou_count > IEMS_EMS_TOU_MAX) {
        write_err(err, err_size, "tou_count %u exceeds %u", (unsigned)ems->tou_count,
                  (unsigned)IEMS_EMS_TOU_MAX);
        return -1;
    }
    if (ems->tou_count > cap) {
        write_err(err, err_size, "tou_count %u exceeds cap %zu", (unsigned)ems->tou_count, cap);
        return -1;
    }
    for (uint32_t i = 0; i < ems->tou_count; i++) {
        if (!tou_time_valid(&ems->tou[i])) {
            write_err(err, err_size, "tou[%u] time out of range", (unsigned)i);
            return -1;
        }
    }

    size_t written = 0;
    for (uint32_t i = 0; i < ems->tou_count; i++) {
        const iems_ems_tou_t *tou = &ems->tou[i];
        uint32_t start_sec = (uint32_t)tou->StHour * 3600u + (uint32_t)tou->StMin * 60u;
        uint32_t end_sec = (uint32_t)tou->EnHour * 3600u + (uint32_t)tou->EnMin * 60u;
        /* Deliberate divergence: v3's cross-day branch would treat a
         * non-midnight start == end as all-day; the module would too. EdgeC
         * skips the slot, matching the c2 planner conversion. */
        if (start_sec == end_sec) continue;
        periods[written++] = (iems_td_period_t){
            .start_sec = start_sec,
            .end_sec = end_sec,
            .target_power_kw = (double)tou->Power,
            .soc_min_pct = (double)tou->SOCLowerLimit,
            .soc_max_pct = tou->SOCUpperLimit == -1 ? 100.0 : (double)tou->SOCUpperLimit,
            .price_class = IEMS_TD_PRICE_NONE};
    }
    *count = written;
    return 0;
}

int iems_coordinator_apply_soc_bounds(iems_microgrid_coordinator_t *coord,
                                      const iems_pcs_settings_t *settings, char *err,
                                      size_t err_size) {
    if (err && err_size > 0u) err[0] = '\0';
    if (!coord || !settings) {
        write_err(err, err_size, "%s is NULL", !coord ? "coord" : "settings");
        return -1;
    }
    if (!settings->ems_present ||
        (!settings->ems.SOCmax_present && !settings->ems.SOCmin_present)) {
        return 0;
    }

    double cur_min = 0.0;
    double cur_max = 0.0;
    if (iems_coordinator_get_soc_bounds(coord, &cur_min, &cur_max) != 0) {
        write_err(err, err_size, "cannot read current SOC bounds");
        return -1;
    }
    double new_min = settings->ems.SOCmin_present ? (double)settings->ems.SOCmin : cur_min;
    double new_max = settings->ems.SOCmax_present ? (double)settings->ems.SOCmax : cur_max;
    if (iems_coordinator_set_soc_bounds(coord, new_min, new_max) != 0) {
        write_err(err, err_size, "set_soc_bounds rejected min=%.1f max=%.1f", new_min, new_max);
        return -1;
    }
    LOG_INFO(LOG_CAT_CORE, "IEMS soc bounds: applied SOCmin=%.1f SOCmax=%.1f", new_min, new_max);
    return 0;
}
