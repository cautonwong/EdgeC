/**
 * @file iems_strategy_priority.c
 * @brief P5-03d c1: pure key-precedence resolution (red-first stub).
 */

#include "iems_strategy_priority.h"

#include <stddef.h>

static iems_prio_error_t stub_result(iems_prio_result_t *out) {
    if (out != NULL) {
        out->value = 0.0;
        out->source = IEMS_PRIO_SOURCE_ABSENT;
        out->deprecated_used = false;
        out->conflict = false;
    }
    return IEMS_PRIO_BAD_INPUT;
}

iems_prio_error_t iems_strategy_priority_resolve_ems(const double *current,
                                                     const double *deprecated,
                                                     iems_prio_result_t *out) {
    (void)current;
    (void)deprecated;
    return stub_result(out);
}

iems_prio_error_t iems_strategy_priority_resolve_lc(const double *override_value,
                                                    const double *base,
                                                    iems_prio_result_t *out) {
    (void)override_value;
    (void)base;
    return stub_result(out);
}
