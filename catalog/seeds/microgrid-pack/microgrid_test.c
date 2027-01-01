/* microgrid-pack hand-checked host test. Expected values are derived from
 * the spec by hand (default config: import 500, export 100, charge 200,
 * discharge 200, soc 20..90, pv_capacity 400, bad confirm 3, good confirm
 * 5, stale 5000), never from the implementation output.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror microgrid.c microgrid_test.c -lm \
 *       -o /tmp/microgrid_test && /tmp/microgrid_test
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "microgrid.h"

static int checks = 0;
static int failures = 0;

static void check_num(int line, const char *name, const char *field,
                      double got, double want) {
    checks++;
    if (!(fabs(got - want) <= 1e-9)) {
        failures++;
        fprintf(stderr, "FAIL line %d %s %s: expected %.12g got %.12g\n",
                line, name, field, want, got);
    }
}

static void check_int(int line, const char *name, const char *field,
                      int got, int want) {
    checks++;
    if (got != want) {
        failures++;
        fprintf(stderr, "FAIL line %d %s %s: expected %d got %d\n",
                line, name, field, want, got);
    }
}

static void check_bool(int line, const char *name, const char *field,
                       bool got, int want) {
    check_int(line, name, field, got ? 1 : 0, want ? 1 : 0);
}

typedef struct {
    int mode;
    double ess;
    double pv_limit;
    double shed2;
    double shed3;
    double pcc;
    double vpp_up;
    double vpp_down;
    int reason;
    int resync_ready;
    int deficit_unresolved;
    int export_unresolved;
    int black_start_placeholder;
    int ess_offline;
} expected_t;

static void expect_decision(int line, const char *name,
                            microgrid_decision_t d, expected_t e) {
    check_int(line, name, "mode", (int)d.mode, e.mode);
    check_num(line, name, "ess_target_kw", d.ess_target_kw, e.ess);
    check_num(line, name, "pv_limit_kw", d.pv_limit_kw, e.pv_limit);
    check_num(line, name, "shed_tier2_kw", d.shed_tier2_kw, e.shed2);
    check_num(line, name, "shed_tier3_kw", d.shed_tier3_kw, e.shed3);
    check_num(line, name, "pcc_target_kw", d.pcc_target_kw, e.pcc);
    check_num(line, name, "vpp_up_kw", d.vpp_up_kw, e.vpp_up);
    check_num(line, name, "vpp_down_kw", d.vpp_down_kw, e.vpp_down);
    check_int(line, name, "reason", (int)d.reason, e.reason);
    check_bool(line, name, "resync_ready", d.resync_ready,
               e.resync_ready);
    check_bool(line, name, "deficit_unresolved", d.deficit_unresolved,
               e.deficit_unresolved);
    check_bool(line, name, "export_unresolved", d.export_unresolved,
               e.export_unresolved);
    check_bool(line, name, "black_start_placeholder",
               d.black_start_placeholder, e.black_start_placeholder);
    check_bool(line, name, "ess_offline", d.ess_offline, e.ess_offline);
}

static void expect_state(int line, const char *name, microgrid_state_t s,
                         int mode, unsigned bad, unsigned good) {
    check_int(line, name, "next_state.mode", (int)s.mode, mode);
    check_int(line, name, "next_state.bad_steps", (int)s.bad_steps,
              (int)bad);
    check_int(line, name, "next_state.good_steps", (int)s.good_steps,
              (int)good);
}

static microgrid_state_t st_connected(void) {
    microgrid_state_t s = {MICROGRID_MODE_GRID_CONNECTED, 0u, 0u};
    return s;
}

static microgrid_state_t st_islanded(void) {
    microgrid_state_t s = {MICROGRID_MODE_ISLANDED, 0u, 0u};
    return s;
}

/* G1 baseline input: pv 200, soc 50, ESS online, loads 300/100/100,
 * bus energized, grid voltage/freq ok, PCC closed. */
static microgrid_input_t base_input(void) {
    microgrid_input_t in = {0};
    in.pv_kw = 200.0;
    in.soc_pct = 50.0;
    in.ess_online = true;
    in.load_critical_kw = 300.0;
    in.load_tier2_kw = 100.0;
    in.load_tier3_kw = 100.0;
    in.grid_voltage_ok = true;
    in.grid_freq_ok = true;
    in.pcc_breaker_closed = true;
    in.bus_energized = true;
    in.black_start_request = false;
    in.inputs_valid = true;
    in.age_ms = 0u;
    return in;
}

static microgrid_input_t input_g2(void) {
    microgrid_input_t in = base_input();
    in.pv_kw = 50.0;
    in.load_critical_kw = 400.0;
    in.load_tier2_kw = 150.0;
    in.load_tier3_kw = 150.0;
    return in;
}

static microgrid_input_t input_g3(void) {
    microgrid_input_t in = base_input();
    in.pv_kw = 0.0;
    in.load_critical_kw = 500.0;
    in.load_tier2_kw = 200.0;
    in.load_tier3_kw = 200.0;
    return in;
}

static microgrid_input_t input_g4(void) {
    microgrid_input_t in = base_input();
    in.pv_kw = 400.0;
    in.load_critical_kw = 100.0;
    in.load_tier2_kw = 50.0;
    in.load_tier3_kw = 50.0;
    return in;
}

static microgrid_input_t input_i1(void) {
    microgrid_input_t in = base_input();
    in.pv_kw = 150.0;
    in.load_critical_kw = 300.0;
    in.load_tier2_kw = 50.0;
    in.load_tier3_kw = 50.0;
    return in;
}

static microgrid_input_t input_i1b(void) {
    microgrid_input_t in = input_i1();
    in.pv_kw = 200.0;
    return in;
}

static microgrid_input_t input_i4(void) {
    microgrid_input_t in = base_input();
    in.pv_kw = 0.0;
    in.load_critical_kw = 600.0;
    in.load_tier2_kw = 10.0;
    in.load_tier3_kw = 10.0;
    return in;
}

static void test_defaults_and_names(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- defaults + reason/mode names --- */
    check_num(__LINE__, "defaults", "pcc_import_limit_kw",
              cfg->pcc_import_limit_kw, 500.0);
    check_num(__LINE__, "defaults", "pcc_export_limit_kw",
              cfg->pcc_export_limit_kw, 100.0);
    check_num(__LINE__, "defaults", "ess_max_charge_kw",
              cfg->ess_max_charge_kw, 200.0);
    check_num(__LINE__, "defaults", "ess_max_discharge_kw",
              cfg->ess_max_discharge_kw, 200.0);
    check_num(__LINE__, "defaults", "soc_min_pct", cfg->soc_min_pct,
              20.0);
    check_num(__LINE__, "defaults", "soc_max_pct", cfg->soc_max_pct,
              90.0);
    check_num(__LINE__, "defaults", "pv_capacity_kw", cfg->pv_capacity_kw,
              400.0);
    check_int(__LINE__, "defaults", "grid_bad_confirm_steps",
              (int)cfg->grid_bad_confirm_steps, 3);
    check_int(__LINE__, "defaults", "grid_good_confirm_steps",
              (int)cfg->grid_good_confirm_steps, 5);
    check_int(__LINE__, "defaults", "stale_limit_ms",
              (int)cfg->stale_limit_ms, 5000);
    check_bool(__LINE__, "config_valid", "default",
               microgrid_config_valid(cfg), true);
    check_bool(__LINE__, "config_valid", "NULL",
               microgrid_config_valid(NULL), false);

    check_int(__LINE__, "reason_name", "standby",
              strcmp(microgrid_reason_name(MICROGRID_REASON_STANDBY),
                     "standby") == 0, true);
    check_int(__LINE__, "reason_name", "import_limit",
              strcmp(microgrid_reason_name(MICROGRID_REASON_IMPORT_LIMIT),
                     "import_limit") == 0, true);
    check_int(__LINE__, "reason_name", "export_limit",
              strcmp(microgrid_reason_name(MICROGRID_REASON_EXPORT_LIMIT),
                     "export_limit") == 0, true);
    check_int(__LINE__, "reason_name", "island_balance",
              strcmp(microgrid_reason_name(MICROGRID_REASON_ISLAND_BALANCE),
                     "island_balance") == 0, true);
    check_int(__LINE__, "reason_name", "island_shed",
              strcmp(microgrid_reason_name(MICROGRID_REASON_ISLAND_SHED),
                     "island_shed") == 0, true);
    check_int(__LINE__, "reason_name", "island_curtail",
              strcmp(microgrid_reason_name(MICROGRID_REASON_ISLAND_CURTAIL),
                     "island_curtail") == 0, true);
    check_int(__LINE__, "reason_name", "grid_disturbance_hold",
              strcmp(microgrid_reason_name(
                         MICROGRID_REASON_GRID_DISTURBANCE_HOLD),
                     "grid_disturbance_hold") == 0, true);
    check_int(__LINE__, "reason_name", "resync",
              strcmp(microgrid_reason_name(MICROGRID_REASON_RESYNC),
                     "resync") == 0, true);
    check_int(__LINE__, "reason_name", "black_start_placeholder",
              strcmp(microgrid_reason_name(
                         MICROGRID_REASON_BLACK_START_PLACEHOLDER),
                     "black_start_placeholder") == 0, true);
    check_int(__LINE__, "reason_name", "offline",
              strcmp(microgrid_reason_name(MICROGRID_REASON_OFFLINE),
                     "offline") == 0, true);
    check_int(__LINE__, "reason_name", "invalid",
              strcmp(microgrid_reason_name(MICROGRID_REASON_INVALID),
                     "invalid") == 0, true);
    check_int(__LINE__, "reason_name", "config_error",
              strcmp(microgrid_reason_name(MICROGRID_REASON_CONFIG_ERROR),
                     "config_error") == 0, true);
    check_int(__LINE__, "mode_name", "grid_connected",
              strcmp(microgrid_mode_name(MICROGRID_MODE_GRID_CONNECTED),
                     "grid_connected") == 0, true);
    check_int(__LINE__, "mode_name", "islanded",
              strcmp(microgrid_mode_name(MICROGRID_MODE_ISLANDED),
                     "islanded") == 0, true);
    check_int(__LINE__, "mode_name", "black_start_placeholder",
              strcmp(microgrid_mode_name(
                         MICROGRID_MODE_BLACK_START_PLACEHOLDER),
                     "black_start_placeholder") == 0, true);

}

static void test_grid_connected(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- G: grid-connected coordination --- */
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = base_input();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G1: net 500-200=300 standby; VPP up 200+100+100=400, down 200+200. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 300.0, .vpp_up = 400.0, .vpp_down = 400.0,
            .reason = MICROGRID_REASON_STANDBY,
        };
        expect_decision(__LINE__, "G1", d, e);
        expect_state(__LINE__, "G1", d.next_state, 0, 0, 0);
    }
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = input_g2();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G2: net 700-50=650 -> deficit 150, ESS 150, PCC 500. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 150.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 500.0, .vpp_up = 350.0, .vpp_down = 250.0,
            .reason = MICROGRID_REASON_IMPORT_LIMIT,
        };
        expect_decision(__LINE__, "G2", d, e);
        expect_state(__LINE__, "G2", d.next_state, 0, 0, 0);
    }
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = input_g3();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G3: net 900 -> deficit 400, ESS 200, shed tier3 200, PCC 500. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 200.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 200.0,
            .pcc = 500.0, .vpp_up = 200.0, .vpp_down = 200.0,
            .reason = MICROGRID_REASON_IMPORT_LIMIT,
        };
        expect_decision(__LINE__, "G3", d, e);
        expect_state(__LINE__, "G3", d.next_state, 0, 0, 0);
    }
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = input_g4();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G4: net -200, export limit 100 -> surplus 100, charge 100. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = -100.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = -100.0, .vpp_up = 300.0, .vpp_down = 500.0,
            .reason = MICROGRID_REASON_EXPORT_LIMIT,
        };
        expect_decision(__LINE__, "G4", d, e);
        expect_state(__LINE__, "G4", d.next_state, 0, 0, 0);
    }
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = input_g4();
        in.soc_pct = 95.0;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G5: soc 95 blocks charge -> surplus 100 curtailed, pv_limit 300. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 300.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = -100.0, .vpp_up = 300.0, .vpp_down = 400.0,
            .reason = MICROGRID_REASON_EXPORT_LIMIT,
        };
        expect_decision(__LINE__, "G5", d, e);
        expect_state(__LINE__, "G5", d.next_state, 0, 0, 0);
    }
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = base_input();
        in.pv_kw = 150.0;
        in.load_critical_kw = 0.0;
        in.load_tier2_kw = 0.0;
        in.load_tier3_kw = 0.0;
        in.soc_pct = 95.0;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G5b: pv 150 < capacity 400, net -150, export limit 100 ->
         * surplus 50, charge blocked -> remaining 50, pv_limit 150-50=100,
         * pcc -100, export_unresolved false. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 100.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = -100.0, .vpp_up = 200.0, .vpp_down = 150.0,
            .reason = MICROGRID_REASON_EXPORT_LIMIT,
        };
        expect_decision(__LINE__, "G5b", d, e);
        expect_state(__LINE__, "G5b", d.next_state, 0, 0, 0);
    }
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = input_g2();
        in.soc_pct = 10.0;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G6: soc 10 <= 20 blocks discharge -> shed tier3 150 instead. */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 150.0,
            .pcc = 500.0, .vpp_up = 150.0, .vpp_down = 250.0,
            .reason = MICROGRID_REASON_IMPORT_LIMIT,
        };
        expect_decision(__LINE__, "G6", d, e);
        expect_state(__LINE__, "G6", d.next_state, 0, 0, 0);
    }

}

static void test_islanded(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- I: islanded coordination --- */
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t in = input_i1();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* I1: net 400-150=250, ESS 200, shed tier3 50, PCC/VPP 0. */
        expected_t e = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 200.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 50.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_SHED,
        };
        expect_decision(__LINE__, "I1", d, e);
        expect_state(__LINE__, "I1", d.next_state, 1, 0, 1);
    }
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t in = input_i1b();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* I1b: net 400-200=200 exactly matched by ESS 200, no shed. */
        expected_t e = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 200.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_BALANCE,
        };
        expect_decision(__LINE__, "I1b", d, e);
        expect_state(__LINE__, "I1b", d.next_state, 1, 0, 1);
    }
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t in = input_g4();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* I2: net -200, charge 200 absorbs all, pv_limit 400 = capacity. */
        expected_t e = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = -200.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_BALANCE,
        };
        expect_decision(__LINE__, "I2", d, e);
        expect_state(__LINE__, "I2", d.next_state, 1, 0, 1);
    }
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t in = base_input();
        in.pv_kw = 200.0;
        in.load_critical_kw = 50.0;
        in.load_tier2_kw = 25.0;
        in.load_tier3_kw = 25.0;
        in.soc_pct = 50.0;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* I2b: net 100-200=-100, ESS charges 100, pv_limit stays at
         * pv_kw 200 (no curtail), reason island_balance. */
        expected_t e = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = -100.0, .pv_limit = 200.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_BALANCE,
        };
        expect_decision(__LINE__, "I2b", d, e);
        expect_state(__LINE__, "I2b", d.next_state, 1, 0, 1);
    }
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t in = input_g4();
        in.soc_pct = 95.0;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* I3: soc 95 blocks charge -> pv_limit 400-200=200, curtail. */
        expected_t e = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 0.0, .pv_limit = 200.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_CURTAIL,
        };
        expect_decision(__LINE__, "I3", d, e);
        expect_state(__LINE__, "I3", d.next_state, 1, 0, 1);
    }
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t in = input_i4();
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* I4: net 620 -> ESS 200, shed tier3+tier2 10+10, 400 unresolved. */
        expected_t e = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 200.0, .pv_limit = 400.0, .shed2 = 10.0, .shed3 = 10.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_SHED,
            .deficit_unresolved = 1,
        };
        expect_decision(__LINE__, "I4", d, e);
        expect_state(__LINE__, "I4", d.next_state, 1, 0, 1);
    }

}

static void test_island_transition(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- T1: island transition debounce + good-data reset --- */
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t bad = base_input();
        bad.grid_voltage_ok = false;
        expected_t hold = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 300.0, .vpp_up = 400.0, .vpp_down = 400.0,
            .reason = MICROGRID_REASON_GRID_DISTURBANCE_HOLD,
        };
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &bad);
        expect_decision(__LINE__, "T1-step1", d, hold);
        expect_state(__LINE__, "T1-step1", d.next_state, 0, 1, 0);
        s = d.next_state;

        d = microgrid_evaluate(cfg, &s, &bad);
        expect_decision(__LINE__, "T1-step2", d, hold);
        expect_state(__LINE__, "T1-step2", d.next_state, 0, 2, 0);
        s = d.next_state;

        d = microgrid_evaluate(cfg, &s, &bad);
        /* third bad -> island this step with island numbers on G1 input */
        expected_t island = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 200.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 100.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_SHED,
        };
        expect_decision(__LINE__, "T1-step3-island", d, island);
        expect_state(__LINE__, "T1-step3-island", d.next_state, 1, 0, 0);
    }
    {
        /* one good step resets bad count: bad, good, bad, bad stays grid */
        microgrid_state_t s = st_connected();
        microgrid_input_t good = base_input();
        microgrid_input_t bad = base_input();
        bad.grid_voltage_ok = false;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &bad);
        expect_state(__LINE__, "T1-reset-bad1", d.next_state, 0, 1, 0);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &good);
        expect_state(__LINE__, "T1-reset-good", d.next_state, 0, 0, 0);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &bad);
        expect_state(__LINE__, "T1-reset-bad2", d.next_state, 0, 1, 0);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &bad);
        expect_state(__LINE__, "T1-reset-bad3", d.next_state, 0, 2, 0);
        check_int(__LINE__, "T1-reset-still-grid", "mode", (int)d.mode, 0);
        check_int(__LINE__, "T1-reset-still-grid", "reason", (int)d.reason,
                  (int)MICROGRID_REASON_GRID_DISTURBANCE_HOLD);
    }

}

static void test_resync(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- T2: resync debounce + good reset on bad step --- */
    {
        microgrid_state_t s = st_islanded();
        microgrid_input_t good = base_input();
        expected_t island = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 200.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 100.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_SHED,
        };
        for (unsigned step = 1; step <= 4u; step++) {
            microgrid_decision_t d = microgrid_evaluate(cfg, &s, &good);
            expect_decision(__LINE__, "T2-hold-island", d, island);
            expect_state(__LINE__, "T2-hold-island", d.next_state, 1, 0,
                         step);
            s = d.next_state;
        }
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &good);
        expected_t resync = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 300.0, .vpp_up = 400.0, .vpp_down = 400.0,
            .reason = MICROGRID_REASON_RESYNC,
            .resync_ready = 1,
        };
        expect_decision(__LINE__, "T2-step5-resync", d, resync);
        expect_state(__LINE__, "T2-step5-resync", d.next_state, 0, 0, 0);
    }
    {
        /* good, good, bad resets good count to 0 */
        microgrid_state_t s = st_islanded();
        microgrid_input_t good = base_input();
        microgrid_input_t bad = base_input();
        bad.grid_freq_ok = false;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &good);
        expect_state(__LINE__, "T2-reset-good1", d.next_state, 1, 0, 1);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &good);
        expect_state(__LINE__, "T2-reset-good2", d.next_state, 1, 0, 2);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &bad);
        expect_state(__LINE__, "T2-reset-bad", d.next_state, 1, 0, 0);
        check_int(__LINE__, "T2-reset-bad", "mode", (int)d.mode, 1);
        check_int(__LINE__, "T2-reset-bad", "reason", (int)d.reason,
                  (int)MICROGRID_REASON_ISLAND_SHED);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &good);
        expect_state(__LINE__, "T2-reset-good3", d.next_state, 1, 0, 1);
    }

}

static void test_black_start(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- B1: black-start placeholder (no success claim) --- */
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = base_input();
        in.bus_energized = false;
        in.black_start_request = true;
        expected_t placeholder = {
            .mode = MICROGRID_MODE_BLACK_START_PLACEHOLDER,
            .ess = 0.0, .pv_limit = 0.0, .shed2 = 100.0, .shed3 = 100.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_BLACK_START_PLACEHOLDER,
            .black_start_placeholder = 1,
        };
        for (unsigned step = 1; step <= 3u; step++) {
            microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
            expect_decision(__LINE__, "B1-placeholder", d, placeholder);
            expect_state(__LINE__, "B1-placeholder", d.next_state, 2, 0, 0);
            s = d.next_state;
        }
        /* request false still placeholder (bus de-energized drives it) */
        in.black_start_request = false;
        {
            microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
            expect_decision(__LINE__, "B1-no-request", d, placeholder);
            expect_state(__LINE__, "B1-no-request", d.next_state, 2, 0, 0);
        }
        /* bus restored with good grid -> GRID_CONNECTED, G1 numbers */
        {
            microgrid_input_t restored = base_input();
            microgrid_decision_t d =
                microgrid_evaluate(cfg, &s, &restored);
            expected_t e = {
                .mode = MICROGRID_MODE_GRID_CONNECTED,
                .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
                .pcc = 300.0, .vpp_up = 400.0, .vpp_down = 400.0,
                .reason = MICROGRID_REASON_STANDBY,
            };
            expect_decision(__LINE__, "B1-restore-grid-good", d, e);
            expect_state(__LINE__, "B1-restore-grid-good", d.next_state,
                         0, 0, 0);
        }
        /* bus restored with bad grid -> ISLANDED with island numbers */
        {
            microgrid_input_t restored = base_input();
            restored.grid_voltage_ok = false;
            microgrid_decision_t d =
                microgrid_evaluate(cfg, &s, &restored);
            expected_t e = {
                .mode = MICROGRID_MODE_ISLANDED,
                .ess = 200.0, .pv_limit = 400.0, .shed2 = 0.0,
                .shed3 = 100.0,
                .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
                .reason = MICROGRID_REASON_ISLAND_SHED,
            };
            expect_decision(__LINE__, "B1-restore-grid-bad", d, e);
            expect_state(__LINE__, "B1-restore-grid-bad", d.next_state,
                         1, 0, 0);
        }
    }

}

static void test_invalid_inputs(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- N1: bad input values -> invalid all zero, mode/state unchanged --- */
    {
        microgrid_state_t s = st_islanded();
        s.good_steps = 2u;
        expected_t invalid_island = {
            .mode = MICROGRID_MODE_ISLANDED,
            .reason = MICROGRID_REASON_INVALID,
        };
        microgrid_input_t in = base_input();
        in.pv_kw = NAN;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-pv-nan", d, invalid_island);
        expect_state(__LINE__, "N1-pv-nan", d.next_state, 1, 0, 2);

        in = base_input();
        in.pv_kw = -1.0;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-pv-neg", d, invalid_island);
        expect_state(__LINE__, "N1-pv-neg", d.next_state, 1, 0, 2);

        in = base_input();
        in.soc_pct = 101.0;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-soc-101", d, invalid_island);
        expect_state(__LINE__, "N1-soc-101", d.next_state, 1, 0, 2);

        in = base_input();
        in.load_tier2_kw = -5.0;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-tier2-neg", d, invalid_island);
        expect_state(__LINE__, "N1-tier2-neg", d.next_state, 1, 0, 2);

        in = base_input();
        in.load_critical_kw = -0.1;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-critical-neg", d, invalid_island);
        expect_state(__LINE__, "N1-critical-neg", d.next_state, 1, 0, 2);

        in = base_input();
        in.load_tier3_kw = NAN;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-tier3-nan", d, invalid_island);
        expect_state(__LINE__, "N1-tier3-nan", d.next_state, 1, 0, 2);

        in = base_input();
        in.soc_pct = -0.1;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N1-soc-neg", d, invalid_island);
        expect_state(__LINE__, "N1-soc-neg", d.next_state, 1, 0, 2);
    }

}

static void test_stale_and_quality(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- N2: stale / quality false -> invalid, counters preserved --- */
    {
        microgrid_state_t s = st_islanded();
        s.good_steps = 2u;
        expected_t invalid_island = {
            .mode = MICROGRID_MODE_ISLANDED,
            .reason = MICROGRID_REASON_INVALID,
        };
        microgrid_input_t in = base_input();
        in.age_ms = 5001u;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N2-stale", d, invalid_island);
        expect_state(__LINE__, "N2-stale", d.next_state, 1, 0, 2);

        in = base_input();
        in.inputs_valid = false;
        d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "N2-quality", d, invalid_island);
        expect_state(__LINE__, "N2-quality", d.next_state, 1, 0, 2);

        /* connected: bad grid step, invalid step, bad grid step -> still
         * connected with bad=2; one more bad -> island */
        s = st_connected();
        microgrid_input_t bad = base_input();
        bad.grid_voltage_ok = false;
        microgrid_input_t invalid = base_input();
        invalid.inputs_valid = false;
        d = microgrid_evaluate(cfg, &s, &bad);
        expect_state(__LINE__, "N2-seq-bad1", d.next_state, 0, 1, 0);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &invalid);
        check_int(__LINE__, "N2-seq-invalid", "mode", (int)d.mode, 0);
        check_int(__LINE__, "N2-seq-invalid", "reason", (int)d.reason,
                  (int)MICROGRID_REASON_INVALID);
        expect_state(__LINE__, "N2-seq-invalid", d.next_state, 0, 1, 0);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &bad);
        check_int(__LINE__, "N2-seq-still-grid", "mode", (int)d.mode, 0);
        expect_state(__LINE__, "N2-seq-bad2", d.next_state, 0, 2, 0);
        s = d.next_state;
        d = microgrid_evaluate(cfg, &s, &bad);
        check_int(__LINE__, "N2-seq-island", "mode", (int)d.mode, 1);
        check_int(__LINE__, "N2-seq-island", "reason", (int)d.reason,
                  (int)MICROGRID_REASON_ISLAND_SHED);
        expect_state(__LINE__, "N2-seq-bad3-island", d.next_state, 1, 0, 0);
    }

}

static void test_invalid_config(void) {
    /* --- N3: invalid config -> config_error all zero, state preserved --- */
    {
        microgrid_state_t s = st_islanded();
        s.good_steps = 2u;
        expected_t cfg_err = {
            .mode = MICROGRID_MODE_ISLANDED,
            .reason = MICROGRID_REASON_CONFIG_ERROR,
        };
        microgrid_input_t in = base_input();
        microgrid_config_t bad = microgrid_default_config;

        microgrid_config_t c0 = bad;
        c0.soc_min_pct = 50.0;
        c0.soc_max_pct = 50.0;
        check_bool(__LINE__, "N3-soc-band", "config_valid",
                   microgrid_config_valid(&c0), false);
        microgrid_decision_t d = microgrid_evaluate(&c0, &s, &in);
        expect_decision(__LINE__, "N3-soc-band", d, cfg_err);
        expect_state(__LINE__, "N3-soc-band", d.next_state, 1, 0, 2);

        microgrid_config_t c1 = bad;
        c1.pcc_import_limit_kw = 0.0;
        check_bool(__LINE__, "N3-import-zero", "config_valid",
                   microgrid_config_valid(&c1), false);
        d = microgrid_evaluate(&c1, &s, &in);
        expect_decision(__LINE__, "N3-import-zero", d, cfg_err);
        expect_state(__LINE__, "N3-import-zero", d.next_state, 1, 0, 2);

        microgrid_config_t c2 = bad;
        c2.grid_bad_confirm_steps = 0u;
        check_bool(__LINE__, "N3-confirm-zero", "config_valid",
                   microgrid_config_valid(&c2), false);
        d = microgrid_evaluate(&c2, &s, &in);
        expect_decision(__LINE__, "N3-confirm-zero", d, cfg_err);
        expect_state(__LINE__, "N3-confirm-zero", d.next_state, 1, 0, 2);

        microgrid_config_t c3 = bad;
        c3.pv_capacity_kw = NAN;
        check_bool(__LINE__, "N3-pv-nan", "config_valid",
                   microgrid_config_valid(&c3), false);
        d = microgrid_evaluate(&c3, &s, &in);
        expect_decision(__LINE__, "N3-pv-nan", d, cfg_err);
        expect_state(__LINE__, "N3-pv-nan", d.next_state, 1, 0, 2);

        /* extra config_valid negatives */
        microgrid_config_t c4 = bad;
        c4.pcc_export_limit_kw = -1.0;
        check_bool(__LINE__, "N3-export-neg", "config_valid",
                   microgrid_config_valid(&c4), false);
        c4 = bad;
        c4.ess_max_charge_kw = 0.0;
        check_bool(__LINE__, "N3-charge-zero", "config_valid",
                   microgrid_config_valid(&c4), false);
        c4 = bad;
        c4.ess_max_discharge_kw = NAN;
        check_bool(__LINE__, "N3-discharge-nan", "config_valid",
                   microgrid_config_valid(&c4), false);
        c4 = bad;
        c4.soc_min_pct = -1.0;
        check_bool(__LINE__, "N3-socmin-neg", "config_valid",
                   microgrid_config_valid(&c4), false);
        c4 = bad;
        c4.soc_max_pct = 101.0;
        check_bool(__LINE__, "N3-socmax-101", "config_valid",
                   microgrid_config_valid(&c4), false);
        c4 = bad;
        c4.grid_good_confirm_steps = 0u;
        check_bool(__LINE__, "N3-good-zero", "config_valid",
                   microgrid_config_valid(&c4), false);
        c4 = bad;
        c4.stale_limit_ms = 0u;
        check_bool(__LINE__, "N3-stale-zero", "config_valid",
                   microgrid_config_valid(&c4), false);
    }

}

static void test_ess_offline(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- N4: ESS offline --- */
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = input_g2();
        in.ess_online = false;
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        /* G2 input offline: ess 0, shed tier3 150, pcc 500, VPP up 150 */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 150.0,
            .pcc = 500.0, .vpp_up = 150.0, .vpp_down = 50.0,
            .reason = MICROGRID_REASON_IMPORT_LIMIT,
            .ess_offline = 1,
        };
        expect_decision(__LINE__, "N4-grid-offline", d, e);
        expect_state(__LINE__, "N4-grid-offline", d.next_state, 0, 0, 0);

        s = st_islanded();
        in = base_input();
        in.pv_kw = 0.0;
        in.load_critical_kw = 300.0;
        in.load_tier2_kw = 100.0;
        in.load_tier3_kw = 100.0;
        in.ess_online = false;
        d = microgrid_evaluate(cfg, &s, &in);
        /* island offline: net 500 -> shed tier3 100 + tier2 100, 300 left */
        expected_t e2 = {
            .mode = MICROGRID_MODE_ISLANDED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 100.0, .shed3 = 100.0,
            .pcc = 0.0, .vpp_up = 0.0, .vpp_down = 0.0,
            .reason = MICROGRID_REASON_ISLAND_SHED,
            .deficit_unresolved = 1,
            .ess_offline = 1,
        };
        expect_decision(__LINE__, "N4-island-offline", d, e2);
        expect_state(__LINE__, "N4-island-offline", d.next_state, 1, 0, 1);
    }

}

static void test_export_pv_limit(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;

    /* --- export_unresolved independent field --- */
    {
        microgrid_state_t s = st_connected();
        microgrid_input_t in = base_input();
        in.pv_kw = 1200.0;
        in.load_critical_kw = 0.0;
        in.load_tier2_kw = 0.0;
        in.load_tier3_kw = 0.0;
        /* net -1200 -> surplus 1100, charge 200, remaining 900 <= pv 1200:
         * pv_limit = 1200-900 = 300, pcc = 0 - min(1200,300) + 200 = -100,
         * export_unresolved false (pv-based limit). */
        expected_t e = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = -200.0, .pv_limit = 300.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = -100.0, .vpp_up = 200.0, .vpp_down = 1200.0,
            .reason = MICROGRID_REASON_EXPORT_LIMIT,
        };
        microgrid_decision_t d = microgrid_evaluate(cfg, &s, &in);
        expect_decision(__LINE__, "export-pv-limit", d, e);
        expect_state(__LINE__, "export-pv-limit", d.next_state, 0, 0, 0);
    }

}

static void test_null_safety(void) {
    const microgrid_config_t *cfg = &microgrid_default_config;
    const expected_t zero_exp = {
        .mode = MICROGRID_MODE_GRID_CONNECTED,
        .reason = MICROGRID_REASON_INVALID,
    };

    /* --- NULL safety --- */
    {
        microgrid_state_t s = st_islanded();
        s.good_steps = 2u;
        microgrid_input_t in = base_input();

        microgrid_decision_t d = microgrid_evaluate(cfg, &s, NULL);
        expected_t invalid_island = {
            .mode = MICROGRID_MODE_ISLANDED,
            .reason = MICROGRID_REASON_INVALID,
        };
        expect_decision(__LINE__, "NULL-input", d, invalid_island);
        expect_state(__LINE__, "NULL-input", d.next_state, 1, 0, 2);

        d = microgrid_evaluate(NULL, &s, &in);
        expected_t cfg_err = {
            .mode = MICROGRID_MODE_ISLANDED,
            .reason = MICROGRID_REASON_CONFIG_ERROR,
        };
        expect_decision(__LINE__, "NULL-cfg", d, cfg_err);
        expect_state(__LINE__, "NULL-cfg", d.next_state, 1, 0, 2);

        /* NULL state treated as initial grid-connected state */
        d = microgrid_evaluate(cfg, NULL, &in);
        expected_t g1 = {
            .mode = MICROGRID_MODE_GRID_CONNECTED,
            .ess = 0.0, .pv_limit = 400.0, .shed2 = 0.0, .shed3 = 0.0,
            .pcc = 300.0, .vpp_up = 400.0, .vpp_down = 400.0,
            .reason = MICROGRID_REASON_STANDBY,
        };
        expect_decision(__LINE__, "NULL-state", d, g1);
        expect_state(__LINE__, "NULL-state", d.next_state, 0, 0, 0);

        microgrid_input_t bad = base_input();
        bad.inputs_valid = false;
        d = microgrid_evaluate(cfg, NULL, &bad);
        expect_decision(__LINE__, "NULL-state-invalid", d, zero_exp);
        expect_state(__LINE__, "NULL-state-invalid", d.next_state, 0, 0, 0);
    }

}

int main(void) {
    test_defaults_and_names();
    test_grid_connected();
    test_islanded();
    test_island_transition();
    test_resync();
    test_black_start();
    test_invalid_inputs();
    test_stale_and_quality();
    test_invalid_config();
    test_ess_offline();
    test_export_pv_limit();
    test_null_safety();

    if (failures) {
        fprintf(stderr, "microgrid-pack test FAIL: %d failures (%d checks)\n",
                failures, checks);
        return 1;
    }
    printf("microgrid-pack test PASS (%d checks)\n", checks);
    return 0;
}
