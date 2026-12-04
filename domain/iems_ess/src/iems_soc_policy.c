/**
 * @file iems_soc_policy.c
 * @brief W2-03: the one authoritative SOC limit policy.
 */

#include "iems_soc_policy.h"

#include <math.h>
#include <stddef.h>

#define SOC_POLICY_PCT_MIN 0.0
#define SOC_POLICY_PCT_MAX 100.0

void iems_soc_policy_default(iems_soc_policy_t *out) {
    if (!out) return;
    *out = (iems_soc_policy_t){
        .hard_min_pct = IEMS_SOC_POLICY_DEFAULT_HARD_MIN_PCT,
        .hard_max_pct = IEMS_SOC_POLICY_DEFAULT_HARD_MAX_PCT,
        .soft_min_pct = IEMS_SOC_POLICY_DEFAULT_SOFT_MIN_PCT,
        .soft_max_pct = IEMS_SOC_POLICY_DEFAULT_SOFT_MAX_PCT,
        .keep_target_pct = IEMS_SOC_POLICY_DEFAULT_KEEP_TARGET_PCT,
    };
}

bool iems_soc_policy_valid(const iems_soc_policy_t *p) {
    if (!p) return false;
    const double values[] = {p->hard_min_pct, p->hard_max_pct, p->soft_min_pct, p->soft_max_pct,
                             p->keep_target_pct};
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        if (!isfinite(values[i])) return false;
        if (values[i] < SOC_POLICY_PCT_MIN || values[i] > SOC_POLICY_PCT_MAX) return false;
    }
    if (!(p->hard_min_pct <= p->soft_min_pct)) return false;
    if (!(p->soft_min_pct <= p->keep_target_pct)) return false;
    if (!(p->keep_target_pct <= p->soft_max_pct)) return false;
    if (!(p->soft_max_pct <= p->hard_max_pct)) return false;
    if (!(p->hard_min_pct < p->hard_max_pct)) return false;
    if (!(p->soft_min_pct < p->soft_max_pct)) return false;
    return true;
}

double iems_soc_policy_clamp(const iems_soc_policy_t *policy, double soc_pct) {
    if (!policy) return SOC_POLICY_PCT_MIN;
    if (!isfinite(soc_pct)) return policy->hard_min_pct;
    if (soc_pct < policy->hard_min_pct) return policy->hard_min_pct;
    if (soc_pct > policy->hard_max_pct) return policy->hard_max_pct;
    return soc_pct;
}

bool iems_soc_policy_charge_allowed(const iems_soc_policy_t *policy, double soc_pct) {
    if (!policy || !isfinite(soc_pct)) return false;
    return soc_pct < policy->soft_max_pct && soc_pct <= policy->hard_max_pct;
}

bool iems_soc_policy_discharge_allowed(const iems_soc_policy_t *policy, double soc_pct) {
    if (!policy || !isfinite(soc_pct)) return false;
    return soc_pct > policy->soft_min_pct && soc_pct >= policy->hard_min_pct;
}

void iems_soc_policy_keep_thresholds(const iems_soc_policy_t *policy, double *out_active_pct,
                                     double *out_inactive_pct) {
    if (!policy) return;
    if (out_active_pct) *out_active_pct = policy->keep_target_pct;
    if (out_inactive_pct) *out_inactive_pct = policy->hard_max_pct;
}
