/*
 * EdgeC SOC-keep target for trace v2 parity.
 *
 * Drives domain/iems_ess iems_soc_keep.c with the v3 threshold resolver, so the
 * comparison isolates the state machine: the product's policy-derived
 * thresholds are a separate, documented divergence.
 *
 * Input line:  now_ms soc enable active_soc margin charge max_charge strat_type
 * Output line: active power_kw
 */
#include <math.h>
#include <stdio.h>

#include "iems_soc_keep.h"

int main(void) {
    iems_soc_keep_state_t state = iems_soc_keep_state_init();
    double now_ms = 0.0;
    double soc = 0.0;
    int enable = 0;
    double active_soc = 0.0;
    double margin = 0.0;
    double charge = 0.0;
    double max_charge = 0.0;
    int strat = 0;
    while (scanf("%lf %lf %d %lf %lf %lf %lf %d", &now_ms, &soc, &enable, &active_soc, &margin,
                 &charge, &max_charge, &strat) == 8) {
        double active = 0.0;
        double inactive = 0.0;
        if (!iems_soc_keep_resolve_thresholds(active_soc, margin, &active, &inactive)) {
            printf("0 0.000000\n");
            fflush(stdout);
            continue;
        }
        iems_soc_keep_cfg_t cfg = {
            .enable = enable != 0,
            .active_soc_pct = active,
            .inactive_soc_pct = inactive,
            .charge_power_kw = charge,
            .max_charge_power_kw = max_charge,
            .delay_on_ms = 3000u,
            .delay_off_ms = 3000u,
        };
        iems_soc_keep_input_t in = {
            .now_ms = (uint64_t)now_ms,
            .soc_pct = soc,
            .strategy_type = strat,
            .enabled = enable != 0,
        };
        iems_soc_keep_decision_t decision = iems_soc_keep_evaluate(&cfg, &state, &in);
        state = decision.next_state;
        printf("%d %.6f\n", decision.active ? 1 : 0, decision.target_power_kw);
        fflush(stdout);
    }
    return 0;
}
