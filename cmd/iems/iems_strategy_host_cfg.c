/**
 * @file iems_strategy_host_cfg.c
 * @brief P5-03b c10b: pure assembly of iems_strategy_host_config_t from EMS
 * settings.
 */

#include "iems_strategy_host_cfg.h"

/* Red stub: reports OK but writes nothing; A1-A6 must fail until the assembly
 * below composes the two mappers. */
iems_host_cfg_status_t iems_strategy_host_cfg_from_ems(iems_microgrid_coordinator_t *coord,
                                                       const iems_ems_settings_t *ems,
                                                       bool ems_present,
                                                       iems_td_period_t *periods, size_t cap,
                                                       size_t *period_count,
                                                       iems_strategy_host_config_t *out) {
    (void)coord;
    (void)ems;
    (void)ems_present;
    (void)periods;
    (void)cap;
    (void)period_count;
    (void)out;
    return IEMS_HOST_CFG_OK;
}
