/**
 * @file iems_coordinator_settings.c
 * @brief P5-03b/c3: pure mapping of typed EMS TOU settings to coordinator periods.
 */

#include "iems_coordinator_settings.h"

int iems_coordinator_plan_from_ems(const iems_ems_settings_t *ems, iems_td_period_t *periods,
                                   size_t cap, size_t *count, char *err, size_t err_size) {
    (void)ems;
    (void)periods;
    (void)cap;
    (void)err;
    (void)err_size;
    if (count) *count = 0;
    return -1;
}
