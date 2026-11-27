/**
 * @file iems_soc_keep_cfg.c
 * @brief P5-03b c10a: typed EMS settings to iems_strategy_config_t.soc_keep.
 */

#include "iems_soc_keep_cfg.h"

iems_soc_cfg_status_t iems_soc_keep_cfg_apply(const iems_ems_settings_t *ems, bool ems_present,
                                              iems_strategy_config_t *cfg) {
    (void)ems;
    (void)ems_present;
    (void)cfg;
    return IEMS_SOC_CFG_OK;
}
