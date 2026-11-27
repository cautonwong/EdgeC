/**
 * @file iems_coordinator_settings.h
 * @brief P5-03b/c3: pure mapping of typed EMS TOU settings to coordinator periods.
 *
 * Data shape: ems_cfg.json's typed tou[] (iems_ems_settings_t, P2-02a) becomes
 * the coordinator's iems_td_period_t[] table. The mapping keeps each slot's
 * target power and per-slot SOC bounds so they reach iems_td_evaluate intact.
 *
 * The converter is pure: no IO, no clock, no mutable globals. It validates
 * every slot before writing anything, so on -1 the output is untouched and
 * *count is 0; callers must discard the output on the return code.
 */

#ifndef IEMS_COORDINATOR_SETTINGS_H
#define IEMS_COORDINATOR_SETTINGS_H

#include <stddef.h>

#include "iems_pcs_settings.h"
#include "iems_tou_demand.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Convert ems->tou[] into a period table.
 *
 * Per slot: start_sec = StHour*3600 + StMin*60, end_sec = EnHour*3600 +
 * EnMin*60. StHour 0..23, EnHour 0..24 (24 only with EnMin 0), minutes 0..59;
 * anything else is -1 with err naming the slot. A zero-length slot
 * (start_sec == end_sec, including 00:00-00:00) is skipped. This is a
 * deliberate EdgeC choice: v3's cross-day branch would treat a non-midnight
 * start == end slot as all-day; the migration does not adopt that placeholder
 * semantics, and the c2 planner path skips it too. soc_min = SOCLowerLimit;
 * soc_max = 100 when SOCUpperLimit is -1 else SOCUpperLimit; price_class is
 * NONE.
 *
 * @param cap     periods capacity; must be > 0 and >= tou_count
 * @param count   written period count on success, 0 on failure
 * @param err     failure reason ("tou[i] ..." for slot errors); cleared on entry
 * @return 0 on success, -1 on invalid arguments, tou_count > 6, or a bad slot.
 */
int iems_coordinator_plan_from_ems(const iems_ems_settings_t *ems, iems_td_period_t *periods,
                                   size_t cap, size_t *count, char *err, size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_COORDINATOR_SETTINGS_H */
