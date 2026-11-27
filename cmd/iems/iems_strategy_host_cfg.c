/**
 * @file iems_strategy_host_cfg.c
 * @brief P5-03b c10b: pure assembly of iems_strategy_host_config_t from EMS
 * settings.
 */

#include "iems_strategy_host_cfg.h"

#include "iems_coordinator_settings.h"
#include "iems_soc_keep_cfg.h"

iems_host_cfg_status_t iems_strategy_host_cfg_from_ems(iems_microgrid_coordinator_t *coord,
                                                       const iems_ems_settings_t *ems,
                                                       bool ems_present,
                                                       iems_td_period_t *periods, size_t cap,
                                                       size_t *period_count,
                                                       iems_strategy_host_config_t *out) {
    if (coord == NULL || periods == NULL || period_count == NULL || out == NULL) {
        return IEMS_HOST_CFG_BAD_INPUT;
    }
    if (cap == 0u) return IEMS_HOST_CFG_BAD_INPUT;
    if (!ems_present) return IEMS_HOST_CFG_ABSENT;

    /* Every field outside SOC-keep and the period table stays at zero: PF/EV
     * are disabled and ev_phase is zero until a new data point enables them. */
    iems_strategy_host_config_t cfg = {0};
    if (iems_soc_keep_cfg_apply(ems, true, &cfg.cfg) != IEMS_SOC_CFG_OK) {
        return IEMS_HOST_CFG_BAD_INPUT;
    }

    char err[64];
    if (iems_coordinator_plan_from_ems(ems, periods, cap, period_count, err, sizeof err) != 0) {
        return IEMS_HOST_CFG_BAD_INPUT;
    }

    cfg.coord = coord;
    cfg.periods = periods;
    cfg.period_count = *period_count;
    cfg.beat_ms = 100u;
    *out = cfg;
    return IEMS_HOST_CFG_OK;
}
