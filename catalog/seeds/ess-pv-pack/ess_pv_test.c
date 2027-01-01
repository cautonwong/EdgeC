/* ess-pv-pack hand-checked host test. Expected values are derived from the
 * spec by hand (default config: margin 10, demand_limit 400, soc 10..95,
 * charge/discharge 100, ramp 50, deadband 2, stale 5000), never from the
 * implementation output.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror ess_pv.c ess_pv_test.c -lm \
 *       -o /tmp/ess_pv_test && /tmp/ess_pv_test
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#include "ess_pv.h"

static int failures;

static ess_pv_input_t input_at(double grid, double pv, double demand,
                               double soc) {
    ess_pv_input_t in = {0};
    in.grid_kw = grid;
    in.pv_kw = pv;
    in.demand_kw = demand;
    in.soc_pct = soc;
    in.pcs_online = true;
    in.inputs_valid = true;
    in.age_ms = 0;
    return in;
}

static void expect_decision(const char *name, ess_pv_decision_t d,
                            double target, double pv_limit, double vpp_up,
                            double vpp_down, double shaved, bool unresolved,
                            ess_pv_reason_t reason) {
    int bad = 0;
    if (fabs(d.target_kw - target) > 1e-9) bad = 1;
    if (fabs(d.pv_limit_kw - pv_limit) > 1e-9) bad = 1;
    if (fabs(d.vpp_up_kw - vpp_up) > 1e-9) bad = 1;
    if (fabs(d.vpp_down_kw - vpp_down) > 1e-9) bad = 1;
    if (fabs(d.demand_shaved_kw - shaved) > 1e-9) bad = 1;
    if (d.export_unresolved != unresolved) bad = 1;
    if (d.reason != reason) bad = 1;
    if (fabs(d.next_state.prev_target_kw - target) > 1e-9) bad = 1;
    if (!bad) return;
    fprintf(stderr,
            "FAIL %s: got target=%.3f pv_limit=%.3f vpp_up=%.3f "
            "vpp_down=%.3f shaved=%.3f unresolved=%d reason=%s next=%.3f; "
            "want target=%.3f pv_limit=%.3f vpp_up=%.3f vpp_down=%.3f "
            "shaved=%.3f unresolved=%d reason=%s\n",
            name, d.target_kw, d.pv_limit_kw, d.vpp_up_kw, d.vpp_down_kw,
            d.demand_shaved_kw, d.export_unresolved ? 1 : 0,
            ess_pv_reason_name(d.reason), d.next_state.prev_target_kw, target,
            pv_limit, vpp_up, vpp_down, shaved, unresolved ? 1 : 0,
            ess_pv_reason_name(reason));
    failures++;
}

int main(void) {
    const ess_pv_config_t *cfg = &ess_pv_default_config;
    if (!ess_pv_config_valid(cfg)) {
        fprintf(stderr, "FAIL default config must be valid\n");
        failures++;
    }

    ess_pv_state_t state = {0.0};
    ess_pv_input_t in;
    ess_pv_decision_t d;

    /* A: demand shaving with ramp: grid 500, demand 480 -> desired 80,
     * ramp 50 from 0 -> target 50; shaved 50; protection cap 490. */
    state.prev_target_kw = 0.0;
    in = input_at(500.0, 50.0, 480.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("A-demand-shave-ramp", d, 50.0, 50.0, 50.0, 150.0, 50.0,
                    false, ESS_PV_REASON_DEMAND_SHAVE);

    /* B: anti-reverse absorption bypasses ramp: grid -60, margin 10 ->
     * absorb 70 (prev 50, ramp 50 would allow only -25); full absorb. */
    state.prev_target_kw = 50.0;
    in = input_at(-60.0, 200.0, 0.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("B-anti-reverse-absorb", d, -70.0, 200.0, 0.0, 30.0, 0.0,
                    false, ESS_PV_REASON_ANTI_REVERSE_ABSORB);

    /* C: export beyond charge capability: grid -150 -> need 160, absorb
     * capped at -100 -> 60 unabsorbed -> PV limit 300-60=240. */
    state.prev_target_kw = 0.0;
    in = input_at(-150.0, 300.0, 0.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("C-export-curtail", d, -100.0, 240.0, 0.0, 0.0, 0.0,
                    true, ESS_PV_REASON_PV_CURTAIL);

    /* D: SOC full (96 >= 95) blocks charging: need 50, unabsorbed 50 ->
     * PV limit 120-50=70; reason pv_curtail (not soc_limit). */
    state.prev_target_kw = 0.0;
    in = input_at(-40.0, 120.0, 0.0, 96.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("D-soc-full-curtail", d, 0.0, 70.0, 0.0, 0.0, 0.0, true,
                    ESS_PV_REASON_PV_CURTAIL);

    /* E: standby with full VPP headroom: up=min(100,290)=100, down=100. */
    state.prev_target_kw = 0.0;
    in = input_at(300.0, 0.0, 300.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("E-standby-vpp-full", d, 0.0, 0.0, 100.0, 100.0, 0.0,
                    false, ESS_PV_REASON_STANDBY);

    /* F: VPP up limited by anti-reverse headroom: protection cap
     * grid-margin = 60-10 = 50 -> up 50, down 100. */
    state.prev_target_kw = 0.0;
    in = input_at(60.0, 0.0, 300.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("F-vpp-up-headroom", d, 0.0, 0.0, 50.0, 100.0, 0.0, false,
                    ESS_PV_REASON_STANDBY);

    /* G: deadband: demand 401 -> desired 1 < deadband 2 -> 0; shaved 0. */
    state.prev_target_kw = 0.0;
    in = input_at(200.0, 0.0, 401.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("G-deadband", d, 0.0, 0.0, 100.0, 100.0, 0.0, false,
                    ESS_PV_REASON_STANDBY);

    /* H: anti-reverse cap clamps demand discharge: grid 60 -> cap 50,
     * desired 80 -> target 50 (prev 80 allows ramp down to 50). */
    state.prev_target_kw = 80.0;
    in = input_at(60.0, 0.0, 480.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("H-anti-reverse-cap", d, 50.0, 0.0, 0.0, 150.0, 50.0,
                    false, ESS_PV_REASON_ANTI_REVERSE_CAP);

    /* I: SOC floor blocks demand discharge: soc 9 <= 10 -> cap_dis 0,
     * target 0, shaved 0, up 0, down 100 (charge headroom). */
    state.prev_target_kw = 0.0;
    in = input_at(500.0, 0.0, 480.0, 9.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("I-soc-floor", d, 0.0, 0.0, 0.0, 100.0, 0.0, false,
                    ESS_PV_REASON_SOC_LIMIT);

    /* J: bad data NaN grid -> all zero invalid. */
    state.prev_target_kw = 50.0;
    in = input_at(NAN, 50.0, 480.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("J-nan-grid", d, 0.0, 0.0, 0.0, 0.0, 0.0, false,
                    ESS_PV_REASON_INVALID);

    /* K: bad quality (inputs_valid false), rest same as A -> invalid. */
    state.prev_target_kw = 0.0;
    in = input_at(500.0, 50.0, 480.0, 50.0);
    in.inputs_valid = false;
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("K-bad-quality", d, 0.0, 0.0, 0.0, 0.0, 0.0, false,
                    ESS_PV_REASON_INVALID);

    /* L: PCS offline with export: grid -30 -> need 40, absorbed 0 -> PV
     * limit 100-40=60, unresolved; target/VPP/shaved zero, reason offline. */
    state.prev_target_kw = 0.0;
    in = input_at(-30.0, 100.0, 0.0, 50.0);
    in.pcs_online = false;
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("L-offline-curtail", d, 0.0, 60.0, 0.0, 0.0, 0.0, true,
                    ESS_PV_REASON_OFFLINE);

    /* M: stale input age 6000 > 5000 -> invalid. */
    state.prev_target_kw = 0.0;
    in = input_at(500.0, 50.0, 480.0, 50.0);
    in.age_ms = 6000u;
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("M-stale-input", d, 0.0, 0.0, 0.0, 0.0, 0.0, false,
                    ESS_PV_REASON_INVALID);

    /* N: out-of-range config, four cases -> invalid config + fail-closed. */
    {
        ess_pv_config_t bad[4];
        const char *names[4] = {"N-soc-band", "N-ramp-zero",
                                "N-margin-neg", "N-max-charge-zero"};
        for (int i = 0; i < 4; i++) bad[i] = ess_pv_default_config;
        bad[0].soc_min_pct = 50.0;
        bad[0].soc_max_pct = 50.0;
        bad[1].ramp_kw_per_step = 0.0;
        bad[2].anti_reverse_margin_kw = -1.0;
        bad[3].max_charge_kw = 0.0;
        state.prev_target_kw = 0.0;
        in = input_at(500.0, 50.0, 480.0, 50.0);
        for (int i = 0; i < 4; i++) {
            if (ess_pv_config_valid(&bad[i])) {
                fprintf(stderr, "FAIL %s: config must be invalid\n", names[i]);
                failures++;
            }
            d = ess_pv_evaluate(&bad[i], &state, &in);
            expect_decision(names[i], d, 0.0, 0.0, 0.0, 0.0, 0.0, false,
                            ESS_PV_REASON_CONFIG_ERROR);
        }
    }

    /* O: out-of-range inputs -> invalid (soc 101; pv -5). */
    state.prev_target_kw = 0.0;
    in = input_at(500.0, 50.0, 480.0, 101.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("O-soc-101", d, 0.0, 0.0, 0.0, 0.0, 0.0, false,
                    ESS_PV_REASON_INVALID);
    in = input_at(500.0, -5.0, 480.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("O-pv-negative", d, 0.0, 0.0, 0.0, 0.0, 0.0, false,
                    ESS_PV_REASON_INVALID);

    /* P: deadband acts before ramp: grid 300, demand 300 (<= 400) ->
     * desired 0 < deadband 2 -> desired_eff 0; prev 80, ramp 50 -> target
     * 30 (slew-limited return to standby, not a jump to 0); up 100-30=70,
     * down 30+100=130, standby. */
    state.prev_target_kw = 80.0;
    in = input_at(300.0, 0.0, 300.0, 50.0);
    d = ess_pv_evaluate(cfg, &state, &in);
    expect_decision("P-deadband-ramp-standby", d, 30.0, 0.0, 70.0, 130.0, 0.0,
                    false, ESS_PV_REASON_STANDBY);

    if (failures) {
        fprintf(stderr, "ess-pv-pack host test: %d failures\n", failures);
        return 1;
    }
    printf("ess-pv-pack host test PASS (demand shave / anti-reverse "
           "absorb+cap / pv curtail / soc limit / deadband / vpp / "
           "invalid / offline / stale / config)\n");
    return 0;
}
