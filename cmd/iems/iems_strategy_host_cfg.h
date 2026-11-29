/**
 * @file iems_strategy_host_cfg.h
 * @brief P5-03b c10b: pure assembly of iems_strategy_host_config_t from EMS
 * settings.
 *
 * Data shape: one typed EMS settings object (P2-02a) plus its presence flag
 * becomes a host config. ABSENT is not OK: an unloaded EMS has zeroed fields,
 * so callers must branch on the status and never treat a zeroed cfg as a
 * config 0.
 *
 * Assembly only: the SOC-keep family comes from iems_soc_keep_cfg_apply
 * (c10a), the period table from iems_coordinator_plan_from_ems (c3), PF from
 * the typed settings through v3's pf_load_config fallbacks
 * (strategy_pf_ctrl.c:82-120), and EV by direct casts plus the MaxLoadLimit
 * threshold rule; no threshold or slot rule is copied here. PF is enabled only
 * when ctrl_enable == 1, EV only when PCUEnCtrl == 1; PF fields may be non-zero
 * while disabled because the host gates on the flag, not on the values.
 * ev_phase is built in full only while EV is enabled, from the five Pile* keys
 * and the EV modules' named delay constants; a disabled EV leaves it zero.
 * beat_ms is 100 in this contract. coord is borrowed and must already be
 * initialized; cfg is copied into out; periods stays the caller's buffer and
 * out keeps a borrowed pointer to it, so the buffer must outlive the config.
 *
 * Failure atomicity: ABSENT and BAD_INPUT leave out byte-for-byte unchanged.
 * On BAD_INPUT the periods buffer and *period_count are not a valid result and
 * must be discarded (plan_from_ems sets *period_count to 0).
 *
 * Pure: no IO, no clock, no globals, no allocation; inputs are not modified.
 */

#ifndef IEMS_STRATEGY_HOST_CFG_H
#define IEMS_STRATEGY_HOST_CFG_H

#include <stdbool.h>
#include <stddef.h>

#include "iems_pcs_settings.h"
#include "iems_strategy_host.h"
#include "iems_tou_demand.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_HOST_CFG_OK = 0,
    IEMS_HOST_CFG_ABSENT,
    IEMS_HOST_CFG_BAD_INPUT
} iems_host_cfg_status_t;

/**
 * @brief Assemble the host config from one EMS settings snapshot.
 *
 * @param coord        Borrowed, already initialized coordinator; stored as is.
 * @param ems          Typed EMS settings; read only when ems_present is true.
 * @param ems_present  True only when ems came from a valid loaded file.
 * @param periods      Caller buffer receiving the TOU period table.
 * @param cap          periods capacity; must be > 0 and >= ems->tou_count.
 * @param period_count Written period count on OK; 0 on BAD_INPUT.
 * @param out          Target host config; NULL check fails with BAD_INPUT.
 *
 * @return IEMS_HOST_CFG_OK with every out field written; IEMS_HOST_CFG_ABSENT
 *         when ems_present is false; IEMS_HOST_CFG_BAD_INPUT when an argument
 *         is NULL, cap is 0, or either mapper rejects its input. ABSENT and
 *         BAD_INPUT never write out.
 */
iems_host_cfg_status_t iems_strategy_host_cfg_from_ems(iems_microgrid_coordinator_t *coord,
                                                       const iems_ems_settings_t *ems,
                                                       bool ems_present,
                                                       iems_td_period_t *periods, size_t cap,
                                                       size_t *period_count,
                                                       iems_strategy_host_config_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_HOST_CFG_H */
