/**
 * @file iems_strategy_priority_cfg.h
 * @brief P5-03d c2: typed-loader adapter for the pure per-LC key resolver.
 *
 * Data shape: both inputs are the typed models produced at the config trust
 * boundary (P1-07a lc_user_cfg, P2-02a lc_cfg), never raw JSON. Precedence is
 * the resolver's: lc_user_cfg override > lc_cfg base > ABSENT.
 *
 * ABSENT is not 0: callers must branch on the return code, never on
 * result.value. A configured 0 resolves to OK with source LC_OVERRIDE or
 * LC_BASE. source is only ever LC_OVERRIDE, LC_BASE or ABSENT, and
 * deprecated_used is always false (LC resolver semantics).
 *
 * Presence and value must travel in the same settings struct: base is read
 * only when settings->lc_present is true, so an unloaded zeroed `lc` can never
 * be mistaken for a configured 0. Callers must not pass an lc value whose
 * presence flag they did not take from the same load.
 *
 * Pure: no IO, no clock, no globals, no allocation; inputs are not modified.
 */

#ifndef IEMS_STRATEGY_PRIORITY_CFG_H
#define IEMS_STRATEGY_PRIORITY_CFG_H

#include "iems_lc_user_cfg.h"
#include "iems_pcs_settings.h"
#include "iems_strategy_priority.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Resolve the per-LC PowerLimit from the two typed sources.
 *
 * override: entry named exactly "PowerLimit" in override_cfg, type 0 ->
 *           (double)int_value, type 1 -> double_value. A missing entry or a
 *           NULL override_cfg means ABSENT for that side.
 * base:     settings->lc.PowerLimit (int32 widened), only when settings !=
 *           NULL && settings->lc_present; otherwise ABSENT.
 *
 * Both sides present with different values: conflict = true, the override
 * wins, and the values are never averaged or merged.
 *
 * @return IEMS_PRIO_OK with *out populated; IEMS_PRIO_ABSENT when both sides
 *         are absent; IEMS_PRIO_BAD_INPUT when out is NULL, an entry type is
 *         outside 0/1, or a supplied value is not finite. On BAD_INPUT *out
 *         is reset to {0, ABSENT, false, false} when it is non-NULL.
 */
iems_prio_error_t iems_prio_from_lc_cfg(const iems_lc_user_cfg_t *override_cfg,
                                        const iems_pcs_settings_t *settings,
                                        iems_prio_result_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_PRIORITY_CFG_H */
