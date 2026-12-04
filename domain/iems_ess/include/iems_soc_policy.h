/**
 * @file iems_soc_policy.h
 * @brief W2-03: the one authoritative SOC limit policy for IEMS.
 *
 * Every SOC decision in the product (node power clamp, BESS aggregate window,
 * stream battery guard defaults, SOC-keep thresholds) reads these five values.
 * This header and iems_soc_policy.c are the only place the limit numbers are
 * written; consumers must not repeat literal 5/10/95/98 percent limits.
 *
 * Range order enforced by iems_soc_policy_valid():
 *   0 <= hard_min_pct <= soft_min_pct <= keep_target_pct <= soft_max_pct
 *     <= hard_max_pct <= 100, with hard_min < hard_max and soft_min < soft_max.
 *
 * hard_*  physical equipment protection; never crossed.
 * soft_*  normal operating band; charge is refused at/above soft_max, discharge
 *         at/below soft_min (v3 "充满不充 / 放空不放"). A site band may touch a
 *         hard limit (v3 SOCmin=5 at the 5% floor); it may not cross it.
 * keep_target_pct  SOC-keep entry threshold; the backup charge stops at
 *         hard_max_pct.
 *
 * Pure C11: no IO, clock, globals or allocation.
 */

#ifndef IEMS_SOC_POLICY_H
#define IEMS_SOC_POLICY_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The single default source. Keep IEMS_SOC_POLICY_DEFAULT in sync. */
#define IEMS_SOC_POLICY_DEFAULT_HARD_MIN_PCT 5.0
#define IEMS_SOC_POLICY_DEFAULT_HARD_MAX_PCT 98.0
#define IEMS_SOC_POLICY_DEFAULT_SOFT_MIN_PCT 10.0
#define IEMS_SOC_POLICY_DEFAULT_SOFT_MAX_PCT 95.0
#define IEMS_SOC_POLICY_DEFAULT_KEEP_TARGET_PCT 95.0
/* v3 strategy_sockeep.c:55-73 uses +5 when the configured margin is <= 0.
 * Kept for the legacy resolver only; W2-03 product thresholds come from
 * iems_soc_policy_keep_thresholds(). */
#define IEMS_SOC_KEEP_V3_DEFAULT_MARGIN_PCT 5.0

typedef struct {
    double hard_min_pct;
    double hard_max_pct;
    double soft_min_pct;
    double soft_max_pct;
    double keep_target_pct;
} iems_soc_policy_t;

/* Writes the defaults above. NULL is a no-op. */
void iems_soc_policy_default(iems_soc_policy_t *out);

/* Finite values and the range order documented above. NULL is invalid. */
bool iems_soc_policy_valid(const iems_soc_policy_t *policy);

/* Clamp a SOC sample into [hard_min_pct, hard_max_pct]; non-finite input and
 * NULL policy return hard_min_pct. */
double iems_soc_policy_clamp(const iems_soc_policy_t *policy, double soc_pct);

/* true when the sample may still absorb charge (soc < soft_max_pct and
 * soc <= hard_max_pct). A non-finite sample is refused. */
bool iems_soc_policy_charge_allowed(const iems_soc_policy_t *policy, double soc_pct);

/* true when the sample may still deliver discharge (soc > soft_min_pct and
 * soc >= hard_min_pct). A non-finite sample is refused. */
bool iems_soc_policy_discharge_allowed(const iems_soc_policy_t *policy, double soc_pct);

/**
 * @brief SOC-keep thresholds derived from the policy.
 *
 * active = keep_target_pct; inactive = hard_max_pct. v3 uses a configurable
 * active + margin pair; W2-03 intentionally derives both from the site policy
 * so the values cannot drift (recorded in docs/evidence/IEMS-R1/V3-DIVERGENCES.md).
 */
void iems_soc_policy_keep_thresholds(const iems_soc_policy_t *policy, double *out_active_pct,
                                     double *out_inactive_pct);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_SOC_POLICY_H */
