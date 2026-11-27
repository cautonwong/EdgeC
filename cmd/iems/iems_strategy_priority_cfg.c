/**
 * @file iems_strategy_priority_cfg.c
 * @brief P5-03d c2: typed-loader adapter for the pure per-LC key resolver.
 */

#include "iems_strategy_priority_cfg.h"

#include <stddef.h>

iems_prio_error_t iems_prio_from_lc_cfg(const iems_lc_user_cfg_t *override_cfg,
                                        const iems_pcs_settings_t *settings,
                                        iems_prio_result_t *out) {
    if (out == NULL) return IEMS_PRIO_BAD_INPUT;

    double override_value = 0.0;
    const double *override_key = NULL;
    if (override_cfg != NULL) {
        const iems_lc_entry_t *entry = iems_lc_user_cfg_find(override_cfg, "PowerLimit");
        if (entry != NULL) {
            if (entry->type == IEMS_LC_VALUE_INT) {
                override_value = (double)entry->int_value;
                override_key = &override_value;
            } else if (entry->type == IEMS_LC_VALUE_DOUBLE) {
                override_value = entry->double_value;
                override_key = &override_value;
            } else {
                /* The typed loader only emits 0/1; reject anything else here
                 * rather than coercing it to a number. */
                *out = (iems_prio_result_t){0};
                return IEMS_PRIO_BAD_INPUT;
            }
        }
    }

    /* Presence and value are read from the same settings struct: an unloaded
     * zeroed lc must not become a configured base 0. */
    double base_value = 0.0;
    const double *base_key = NULL;
    if (settings != NULL && settings->lc_present) {
        base_value = (double)settings->lc.PowerLimit;
        base_key = &base_value;
    }

    return iems_strategy_priority_resolve_lc(override_key, base_key, out);
}
