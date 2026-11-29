/**
 * @file iems_coordinator_settings.h
 * @brief P5-03b/c3/c14: typed EMS settings to coordinator periods and SOC
 * bounds.
 *
 * Data shape: ems_cfg.json's typed tou[] (iems_ems_settings_t, P2-02a) becomes
 * the coordinator's iems_td_period_t[] table. The mapping keeps each slot's
 * target power and per-slot SOC bounds so they reach iems_td_evaluate intact.
 *
 * The converter is pure: no IO, no clock, no mutable globals. It validates
 * every slot before writing anything, so on -1 the output is untouched and
 * *count is 0; callers must discard the output on the return code.
 *
 * The SOC bounds apply is the one stateful entry: it writes the loaded
 * SOCmax/SOCmin keys into an initialized coordinator at boot, and the
 * coordinator setter remains the only validator.
 */

#ifndef IEMS_COORDINATOR_SETTINGS_H
#define IEMS_COORDINATOR_SETTINGS_H

#include <stddef.h>

#include "iems_microgrid_coordinator.h"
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

/**
 * @brief Apply the loaded SOCmax/SOCmin keys to the coordinator global bounds.
 *
 * No-op when settings->ems_present is false or both per-key presence flags are
 * false. Otherwise reads the current bounds through the coordinator getter,
 * replaces only the directions whose key is present, and calls
 * iems_coordinator_set_soc_bounds once. The setter is the only validation
 * point; on -1 the coordinator is unchanged. Logs one INFO line per write.
 *
 * @param coord    Initialized coordinator; never NULL in the app path.
 * @param settings Loaded PCS settings; only the ems family is read.
 * @param err      Failure reason; cleared on entry.
 * @return 0 after applying or when there is nothing to apply; -1 on NULL
 *         arguments, a getter failure, or a rejected bounds pair.
 */
int iems_coordinator_apply_soc_bounds(iems_microgrid_coordinator_t *coord,
                                      const iems_pcs_settings_t *settings, char *err,
                                      size_t err_size);

/**
 * @brief Apply the nine loaded ems power keys to the coordinator envelope.
 *
 * No-op when settings->ems_present is false or none of the envelope keys
 * (Pmlmax/K1/Pset/MaxDemand/DemandMargin/chargeMaxPower/dischargeMaxPower) is
 * present. Otherwise reads the current envelope through the coordinator
 * getter, replaces only the directions whose key is present, derives the
 * values the envelope does not carry, and calls
 * iems_coordinator_set_power_envelope once. The setter is the only validator
 * for the five envelope values; K1 (0..100), MaxDemand (>= 0) and
 * DemandMargin (>= 0) are checked here because the envelope cannot see them.
 *
 * Derivations follow v3: demand = min(Pmlmax, MaxDemand) - DemandMargin
 * floored at 0 when MaxDemand is present, else Pmlmax*K1/100 when either
 * Pmlmax or K1 is present (absent K1 keeps v3's initializer default 100);
 * v3's runtime margin turns a 0 Margin into 30. Pset drives the anti-reverse
 * reserve, charge/dischargeMaxPower the PCS magnitudes. EnProtect* values
 * stay in the settings only; they gate no strategy in this slice.
 *
 * @param coord    Initialized coordinator; never NULL in the app path.
 * @param settings Loaded PCS settings; only the ems family is read.
 * @param err      Failure reason; cleared on entry.
 * @return 0 after applying or when there is nothing to apply; -1 on NULL
 *         arguments, a getter failure, an out-of-range key, or a rejected
 *         envelope. The coordinator is unchanged on -1.
 */
int iems_coordinator_apply_power_envelope(iems_microgrid_coordinator_t *coord,
                                          const iems_pcs_settings_t *settings, char *err,
                                          size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_COORDINATOR_SETTINGS_H */
