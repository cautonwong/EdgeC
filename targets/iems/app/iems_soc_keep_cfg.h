/**
 * @file iems_soc_keep_cfg.h
 * @brief P5-03b c10a: typed EMS settings to iems_strategy_config_t.soc_keep.
 *
 * Data shape: the typed EMS settings (P2-02a) plus the presence flag that
 * travelled with them; the output is the soc_keep family of the strategy
 * config. ABSENT is not 0: an unloaded EMS has zeroed fields, so callers must
 * branch on the status and never treat the zeroed soc_keep cfg as a config 0.
 *
 * Mapping (v3 Strategy_SocKeep_cfg_update, strategy_sockeep.c:55-73):
 * enable = (SocKeepModeEnable == 1); any other value is false.
 * active/inactive come from iems_soc_keep_resolve_thresholds: a margin <= 0
 * uses the v3 +5 default, and both thresholds clamp to 0..100.
 * charge_kw = SocKeepChargePower as given, including a negative magnitude; the
 * soc_keep module applies the v3 sign rule. debounce_ms = 0 because the typed
 * keys carry no debounce; the adapter then uses v3's 3000 ms default.
 *
 * Failure atomicity: ABSENT and BAD_INPUT leave cfg byte-for-byte unchanged.
 * OK writes only u.soc_keep; every other family keeps its bytes.
 *
 * Pure: no IO, no clock, no globals, no allocation; inputs are not modified.
 */

#ifndef IEMS_SOC_KEEP_CFG_H
#define IEMS_SOC_KEEP_CFG_H

#include <stdbool.h>

#include "iems_pcs_settings.h"
#include "iems_soc_policy.h"
#include "iems_strategy_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_SOC_CFG_OK = 0,
    IEMS_SOC_CFG_ABSENT,
    IEMS_SOC_CFG_BAD_INPUT
} iems_soc_cfg_status_t;

/**
 * @brief Map the typed EMS SOC-keep fields into cfg->u.soc_keep.
 *
 * @param ems         Typed EMS settings; read only when ems_present is true.
 * @param ems_present True only when ems came from a valid loaded file.
 * @param cfg         Target strategy config; must be non-NULL.
 *
 * @return IEMS_SOC_CFG_OK with u.soc_keep written; IEMS_SOC_CFG_ABSENT when
 *         ems_present is false; IEMS_SOC_CFG_BAD_INPUT when cfg is NULL, ems
 *         is NULL while present, or a source value cannot be mapped (resolver
 *         failure, non-finite charge). ABSENT and BAD_INPUT never write cfg.
 */
iems_soc_cfg_status_t iems_soc_keep_cfg_apply(const iems_ems_settings_t *ems, bool ems_present,
                                              iems_strategy_config_t *cfg);

/**
 * @brief W2-03: map EMS enable/charge into cfg, thresholds from the site policy.
 *
 * A valid policy overrides the v3 SocKeepActiveSOC/SocKeepMargin pair with
 * iems_soc_policy_keep_thresholds() so SOC-keep cannot keep a second limit
 * source. A NULL/invalid policy falls back to the legacy resolver (v3 parity
 * callers and fixtures).
 */
iems_soc_cfg_status_t iems_soc_keep_cfg_apply_policy(const iems_ems_settings_t *ems,
                                                     bool ems_present,
                                                     const iems_soc_policy_t *policy,
                                                     iems_strategy_config_t *cfg);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_SOC_KEEP_CFG_H */
