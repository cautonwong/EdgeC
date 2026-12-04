/**
 * @file iems_soc_keep_cfg.c
 * @brief P5-03b c10a: typed EMS settings to iems_strategy_config_t.soc_keep.
 */

#include "iems_soc_keep_cfg.h"

#include <math.h>
#include <stddef.h>

#include "iems_soc_keep.h"

iems_soc_cfg_status_t iems_soc_keep_cfg_apply(const iems_ems_settings_t *ems, bool ems_present,
                                              iems_strategy_config_t *cfg) {
    return iems_soc_keep_cfg_apply_policy(ems, ems_present, NULL, cfg);
}

iems_soc_cfg_status_t iems_soc_keep_cfg_apply_policy(const iems_ems_settings_t *ems,
                                                     bool ems_present,
                                                     const iems_soc_policy_t *policy,
                                                     iems_strategy_config_t *cfg) {
    if (cfg == NULL) return IEMS_SOC_CFG_BAD_INPUT;
    if (!ems_present) return IEMS_SOC_CFG_ABSENT;
    if (ems == NULL) return IEMS_SOC_CFG_BAD_INPUT;

    double active = 0.0;
    double inactive = 0.0;
    if (iems_soc_policy_valid(policy)) {
        iems_soc_keep_cfg_t mapped = iems_soc_keep_cfg_from_policy(
            policy, ems->SocKeepModeEnable == 1, ems->SocKeepChargePower, 0.0, 0u);
        active = mapped.active_soc_pct;
        inactive = mapped.inactive_soc_pct;
        if (!isfinite(active) || !isfinite(inactive) || active > inactive) {
            return IEMS_SOC_CFG_BAD_INPUT;
        }
    } else if (!iems_soc_keep_resolve_thresholds(ems->SocKeepActiveSOC, ems->SocKeepMargin, &active,
                                                 &inactive)) {
        /* Legacy path: the resolver owns the v3 margin rules. */
        return IEMS_SOC_CFG_BAD_INPUT;
    }
    if (!isfinite(ems->SocKeepChargePower)) return IEMS_SOC_CFG_BAD_INPUT;

    cfg->u.soc_keep.enable = ems->SocKeepModeEnable == 1;
    cfg->u.soc_keep.active_soc = active;
    cfg->u.soc_keep.inactive_soc = inactive;
    cfg->u.soc_keep.charge_kw = ems->SocKeepChargePower;
    cfg->u.soc_keep.debounce_ms = 0;
    return IEMS_SOC_CFG_OK;
}
