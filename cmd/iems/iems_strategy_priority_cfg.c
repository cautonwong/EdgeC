/**
 * @file iems_strategy_priority_cfg.c
 * @brief P5-03d c2: typed-loader adapter for the pure per-LC key resolver.
 */

#include "iems_strategy_priority_cfg.h"

#include <stddef.h>

iems_prio_error_t iems_prio_from_lc_cfg(const iems_lc_user_cfg_t *override_cfg,
                                        const iems_pcs_settings_t *settings,
                                        iems_prio_result_t *out) {
    (void)override_cfg;
    (void)settings;
    if (out == NULL) return IEMS_PRIO_BAD_INPUT;
    *out = (iems_prio_result_t){0};
    /* red: adapter not implemented yet. */
    return IEMS_PRIO_ABSENT;
}
