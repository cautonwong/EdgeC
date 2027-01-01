/* datacenter-pack pure core.  Contract and formulas are in datacenter_pack.h.
 * The UPS runtime is a configurable engineering APPROXIMATION (see header). */
#include "datacenter_pack.h"

#include <math.h>
#include <string.h>

static int range_ok(double v, double lo, double hi) {
    return isfinite(v) && v >= lo && v <= hi;
}

static int config_valid(const dcp_config_t *cfg) {
    for (unsigned i = 0; i < DCP_BRANCH_COUNT; i++) {
        double rated = cfg->branch_rated_a[i];
        if (!range_ok(rated, DCP_MIN_RATED_CURRENT_A, DCP_MAX_CURRENT_A)) {
            return 0;
        }
    }
    if (cfg->overload_permille < 1 || cfg->overload_permille > 2000) {
        return 0;
    }
    if (cfg->unbalance_limit_permille < 1 ||
        cfg->unbalance_limit_permille > 1000) {
        return 0;
    }
    if (cfg->pue_alarm_permille < 1000 || cfg->pue_alarm_permille > 10000) {
        return 0;
    }
    if (!isfinite(cfg->ups_battery_wh) || !(cfg->ups_battery_wh > 0.0) ||
        cfg->ups_battery_wh > DCP_MAX_BATTERY_WH) {
        return 0;
    }
    if (cfg->ups_dod_permille < 1 || cfg->ups_dod_permille > 1000) {
        return 0;
    }
    if (cfg->ups_efficiency_permille < 1 ||
        cfg->ups_efficiency_permille > 1000) {
        return 0;
    }
    if (cfg->ups_aging_permille < 1 || cfg->ups_aging_permille > 1000) {
        return 0;
    }
    if (cfg->runtime_alarm_min < 0 || cfg->runtime_alarm_min > 1440) {
        return 0;
    }
    return 1;
}

static int input_valid(const dcp_input_t *in) {
    if (!range_ok(in->feed_a_w, 0.0, DCP_MAX_POWER_W) ||
        !range_ok(in->feed_b_w, 0.0, DCP_MAX_POWER_W) ||
        !range_ok(in->ups_input_w, 0.0, DCP_MAX_POWER_W) ||
        !range_ok(in->ups_output_w, 0.0, DCP_MAX_POWER_W) ||
        !range_ok(in->it_load_w, 0.0, DCP_MAX_POWER_W)) {
        return 0;
    }
    /* PUE needs a positive IT load and a consistent facility total. */
    if (!(in->it_load_w > 0.0) || !(in->ups_output_w > 0.0)) return 0;
    if (in->feed_a_w + in->feed_b_w < in->it_load_w) return 0;
    for (unsigned i = 0; i < DCP_BRANCH_COUNT; i++) {
        for (unsigned p = 0; p < 3u; p++) {
            if (!range_ok(in->branch_phase_a[i][p], 0.0,
                          DCP_MAX_CURRENT_A)) {
                return 0;
            }
        }
    }
    return 1;
}

/* Non-negative ratio in permille, rounded half away from zero (same
 * convention as taiqu-pack).  Callers guarantee num/den are non-negative
 * and in range; the saturation branch is defensive against NaN/inf. */
static int32_t permille_round(double num, double den) {
    double v = num * 1000.0 / den;
    if (!isfinite(v) || v <= 0.0) return 0;
    if (v >= 2000000000.0) return 2000000000;
    return (int32_t)floor(v + 0.5);
}

static double max3(double a, double b, double c) {
    double m = a > b ? a : b;
    return m > c ? m : c;
}

void dcp_config_default(dcp_config_t *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    /* Example breaker ratings (retune per PDU). */
    cfg->branch_rated_a[0] = 32.0;
    cfg->branch_rated_a[1] = 32.0;
    cfg->branch_rated_a[2] = 16.0;
    cfg->branch_rated_a[3] = 16.0;
    cfg->overload_permille = 1000;
    cfg->unbalance_limit_permille = 200;
    cfg->pue_alarm_permille = 1500;
    /* Example UPS battery estimate inputs (NOT a vendor datasheet). */
    cfg->ups_battery_wh = 1000.0;
    cfg->ups_dod_permille = 800;
    cfg->ups_efficiency_permille = 950;
    cfg->ups_aging_permille = 900;
    cfg->runtime_alarm_min = 10;
}

dcp_status_t dcp_evaluate(const dcp_config_t *cfg, const dcp_input_t *in,
                          dcp_output_t *out) {
    if (!cfg || !in || !out) return DCP_ERR_NULL;
    memset(out, 0, sizeof(*out));
    if (!config_valid(cfg)) return DCP_ERR_CONFIG;
    if (!input_valid(in)) return DCP_ERR_RANGE;

    double total_facility_w = in->feed_a_w + in->feed_b_w;
    double pue = total_facility_w / in->it_load_w;

    /* UPS runtime estimate: usable battery Wh * efficiency -> AC Wh,
     * then minutes at the present UPS output load, floored (conservative). */
    double usable_wh = cfg->ups_battery_wh *
                       ((double)cfg->ups_dod_permille / 1000.0) *
                       ((double)cfg->ups_aging_permille / 1000.0);
    double ac_wh = usable_wh *
                   ((double)cfg->ups_efficiency_permille / 1000.0);
    double runtime_min = floor(ac_wh * 60.0 / in->ups_output_w);
    if (!isfinite(pue) || !isfinite(runtime_min)) return DCP_ERR_RANGE;

    dcp_output_t res;
    memset(&res, 0, sizeof(res));
    res.pue = pue;
    res.ups_runtime_min = runtime_min;
    if (total_facility_w * 1000.0 >
        in->it_load_w * (double)cfg->pue_alarm_permille) {
        res.alarm_flags |= DCP_ALARM_PUE_HIGH;
    }
    if (runtime_min < (double)cfg->runtime_alarm_min) {
        res.alarm_flags |= DCP_ALARM_LOW_RUNTIME;
    }

    for (unsigned i = 0; i < DCP_BRANCH_COUNT; i++) {
        double ia = in->branch_phase_a[i][0];
        double ib = in->branch_phase_a[i][1];
        double ic = in->branch_phase_a[i][2];
        double max_i = max3(ia, ib, ic);
        int32_t load_permille = permille_round(max_i, cfg->branch_rated_a[i]);
        if (load_permille > res.max_branch_load_permille) {
            res.max_branch_load_permille = load_permille;
        }
        if (load_permille > cfg->overload_permille) {
            res.alarm_flags |= DCP_ALARM_OVERLOAD;
        }
        double sum = ia + ib + ic;
        int32_t unbalance_permille = 0;
        if (sum > 0.0) {
            double dev = max3(fabs(3.0 * ia - sum), fabs(3.0 * ib - sum),
                              fabs(3.0 * ic - sum));
            unbalance_permille = permille_round(dev, sum);
        }
        if (unbalance_permille > res.max_unbalance_permille) {
            res.max_unbalance_permille = unbalance_permille;
        }
        if (unbalance_permille > cfg->unbalance_limit_permille) {
            res.alarm_flags |= DCP_ALARM_UNBALANCE;
        }
    }

    *out = res;
    return DCP_OK;
}
