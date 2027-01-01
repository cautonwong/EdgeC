/* marine-pack hand-checked host test. Expected values below are derived by
 * hand from the spec (default config: genset_rated_kw 1000, shore_capacity_kw
 * 500, soc_reserve_pct 30, soc_charge_target_pct 80, battery_max_charge_kw
 * 100, battery_max_discharge_kw 150, assist_load_pct 85, shed_load_pct 95,
 * fuel_density_kg_per_l 0.85, max_age_s 60, max_dt_s 3600), never from the
 * implementation output.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror marine.c marine_test.c -lm
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "marine.h"

static int failures;

typedef struct {
    marine_mode_t mode;
    double load_pct;
    double battery;
    double shore_import;
    int tier;
    double fuel;
    double energy;
    double dist;
    double fpn;
    double sfc;
    marine_alarm_t alarm;
    bool valid;
    double ns_fuel;
    double ns_load;
    double ns_genset;
    double ns_dist;
} want_t;

static bool near(double a, double b) {
    return fabs(a - b) <= 1e-9;
}

static want_t fail_want(const marine_state_t *s) {
    want_t w;
    memset(&w, 0, sizeof(w));
    w.mode = MARINE_MODE_INVALID;
    w.tier = 0;
    w.fuel = s->voyage_fuel_l;
    w.energy = s->voyage_load_energy_kwh;
    w.dist = s->voyage_distance_nm;
    w.fpn = -1.0;
    w.sfc = -1.0;
    w.alarm = MARINE_ALARM_DATA_INVALID;
    w.valid = false;
    w.ns_fuel = s->voyage_fuel_l;
    w.ns_load = s->voyage_load_energy_kwh;
    w.ns_genset = s->voyage_genset_energy_kwh;
    w.ns_dist = s->voyage_distance_nm;
    return w;
}

static void check_decision(const char *name, marine_decision_t d,
                           const want_t *w) {
    int bad = 0;
    if (d.mode != w->mode) bad = 1;
    if (!near(d.genset_load_pct, w->load_pct)) bad = 1;
    if (!near(d.battery_power_kw, w->battery)) bad = 1;
    if (!near(d.shore_import_kw, w->shore_import)) bad = 1;
    if (d.load_shed_tier != w->tier) bad = 1;
    if (!near(d.voyage_fuel_l, w->fuel)) bad = 1;
    if (!near(d.voyage_energy_kwh, w->energy)) bad = 1;
    if (!near(d.voyage_distance_nm, w->dist)) bad = 1;
    if (!near(d.fuel_per_nm, w->fpn)) bad = 1;
    if (!near(d.sfc_g_per_kwh, w->sfc)) bad = 1;
    if (d.alarm != w->alarm) bad = 1;
    if (d.valid != w->valid) bad = 1;
    if (!near(d.next_state.voyage_fuel_l, w->ns_fuel)) bad = 1;
    if (!near(d.next_state.voyage_load_energy_kwh, w->ns_load)) bad = 1;
    if (!near(d.next_state.voyage_genset_energy_kwh, w->ns_genset)) bad = 1;
    if (!near(d.next_state.voyage_distance_nm, w->ns_dist)) bad = 1;
    if (!bad) return;
    fprintf(stderr,
            "FAIL %s: got mode=%s load_pct=%.3f battery=%.3f shore=%.3f "
            "tier=%d fuel=%.3f energy=%.3f dist=%.3f fpn=%.4f sfc=%.3f "
            "alarm=%s valid=%d next={%.3f,%.3f,%.3f,%.3f}; want "
            "mode=%s load_pct=%.3f battery=%.3f shore=%.3f tier=%d fuel=%.3f "
            "energy=%.3f dist=%.3f fpn=%.4f sfc=%.3f alarm=%s valid=%d "
            "next={%.3f,%.3f,%.3f,%.3f}\n",
            name, marine_mode_name(d.mode), d.genset_load_pct,
            d.battery_power_kw, d.shore_import_kw, d.load_shed_tier,
            d.voyage_fuel_l, d.voyage_energy_kwh, d.voyage_distance_nm,
            d.fuel_per_nm, d.sfc_g_per_kwh, marine_alarm_name(d.alarm),
            d.valid ? 1 : 0, d.next_state.voyage_fuel_l,
            d.next_state.voyage_load_energy_kwh,
            d.next_state.voyage_genset_energy_kwh,
            d.next_state.voyage_distance_nm, marine_mode_name(w->mode),
            w->load_pct, w->battery, w->shore_import, w->tier, w->fuel,
            w->energy, w->dist, w->fpn, w->sfc, marine_alarm_name(w->alarm),
            w->valid ? 1 : 0, w->ns_fuel, w->ns_load, w->ns_genset, w->ns_dist);
    failures++;
}

static marine_input_t base_input(void) {
    marine_input_t in;
    memset(&in, 0, sizeof(in));
    in.genset_kw = 0.0;
    in.shore_connected = 0.0;
    in.shore_kw = 0.0;
    in.load_kw = 0.0;
    in.battery_soc_pct = 50.0;
    in.fuel_flow_lph = 0.0;
    in.speed_kn = 0.0;
    in.dt_s = 3600.0;
    in.voyage_reset = 0.0;
    in.data_age_s = 0.0;
    in.quality_good = true;
    return in;
}

static void expect_fail_closed(const char *name, const marine_config_t *cfg,
                               const marine_state_t *st,
                               const marine_input_t *in) {
    marine_decision_t d = marine_evaluate(cfg, st, in);
    want_t w = fail_want(st);
    check_decision(name, d, &w);
}

static void expect_default_fail(const char *name, const marine_state_t *st,
                                const marine_input_t *in) {
    expect_fail_closed(name, &marine_default_config, st, in);
}

/* Default config must be valid and symbolic names must round-trip. */
static void test_defaults(void) {
    const marine_config_t *cfg = &marine_default_config;
    if (!marine_config_valid(cfg)) {
        fprintf(stderr, "FAIL default config must be valid\n");
        failures++;
    }
    if (strcmp(marine_mode_name(MARINE_MODE_HYBRID_ASSIST),
               "hybrid_assist") != 0 ||
        strcmp(marine_alarm_name(MARINE_ALARM_DATA_INVALID),
               "data_invalid") != 0) {
        fprintf(stderr, "FAIL symbolic names mismatch\n");
        failures++;
    }
}

/* A: genset normal, cable 0, shore 0, dt 3600, genset 600, load 800,
 * soc 50, flow 150, speed 10, reset 1, age 0.
 * load_pct = 600/1000*100 = 60 <= 85 -> genset mode.
 * battery: soc 50 < 80 -> charge min(100, 850-600)=100 -> -100.
 * tier: 60 < 95 and not > 85 -> 0. alarm: no warn condition -> ok.
 * fuel = 150*3600/3600 = 150; load_energy = 800; genset_energy = 600;
 * distance = 10*1 = 10; fuel_per_nm = 150/10 = 15;
 * sfc = 150*0.85*1000/600 = 212.5.
 * B: shore, connected 1, shore 300, genset 0, load 300, soc 50, flow 0,
 * speed 0, dt 3600, reset 1.
 * mode = shore. load 300 <= 500 and soc 50 < 80 ->
 * charge min(100, 500-300=200) = 100 -> -100. shore_import = 300.
 * tier 0, alarm ok. fuel 0, load_energy 300, genset_energy 0, dist 0.
 * fuel_per_nm = -1 (no distance), sfc = -1 (no genset energy). */
static void test_genset_normal_and_shore_charge(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;
    want_t w;

    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 600.0;
    in.load_kw = 800.0;
    in.battery_soc_pct = 50.0;
    in.fuel_flow_lph = 150.0;
    in.speed_kn = 10.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_GENSET, .load_pct = 60.0, .battery = -100.0,
        .shore_import = 0.0, .tier = 0, .fuel = 150.0, .energy = 800.0,
        .dist = 10.0, .fpn = 15.0, .sfc = 212.5, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 150.0, .ns_load = 800.0,
        .ns_genset = 600.0, .ns_dist = 10.0
    };
    check_decision("A-genset-normal", d, &w);

    marine_state_init(&state);
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_SHORE, .load_pct = 0.0, .battery = -100.0,
        .shore_import = 300.0, .tier = 0, .fuel = 0.0, .energy = 300.0,
        .dist = 0.0, .fpn = -1.0, .sfc = -1.0, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 0.0, .ns_load = 300.0,
        .ns_genset = 0.0, .ns_dist = 0.0
    };
    check_decision("B-shore-charge", d, &w);
}

/* C: hybrid assist, genset 920, load 920, soc 60, flow 230, speed 12,
 * dt 1800 (= 0.5 h), reset 1.
 * load_pct = 92 > 85 -> hybrid_assist.
 * battery: soc 60 > 30 -> min(150, 920 - 850) = 70 -> +70.
 * tier: 85 < 92 < 95 -> 1. alarm: tier 1 -> warn.
 * fuel = 230*0.5 = 115; load_energy = 920*0.5 = 460;
 * genset_energy = 920*0.5 = 460; distance = 12*0.5 = 6;
 * fuel_per_nm = 115/6; sfc = 115*0.85*1000/460 = 97750/460 = 212.5.
 * D: overload, genset 980, load 980, soc 25 (<= reserve 30), flow 245,
 * speed 0, dt 3600, reset 1.
 * load_pct = 98 > 85 -> hybrid_assist; soc <= 30 -> battery 0.
 * tier: 98 >= 95 -> 2; alarm: tier 2 -> critical.
 * fuel = 245, load_energy = 980, genset_energy = 980, dist 0.
 * fuel_per_nm = -1; sfc = 245*0.85*1000/980 = 212.5. */
static void test_hybrid_assist_and_overload(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;
    want_t w;

    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 920.0;
    in.load_kw = 920.0;
    in.battery_soc_pct = 60.0;
    in.fuel_flow_lph = 230.0;
    in.speed_kn = 12.0;
    in.dt_s = 1800.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_HYBRID_ASSIST, .load_pct = 92.0,
        .battery = 70.0, .shore_import = 0.0, .tier = 1, .fuel = 115.0,
        .energy = 460.0, .dist = 6.0, .fpn = 115.0 / 6.0, .sfc = 212.5,
        .alarm = MARINE_ALARM_WARN, .valid = true, .ns_fuel = 115.0,
        .ns_load = 460.0, .ns_genset = 460.0, .ns_dist = 6.0
    };
    check_decision("C-hybrid-assist", d, &w);

    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 980.0;
    in.load_kw = 980.0;
    in.battery_soc_pct = 25.0;
    in.fuel_flow_lph = 245.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_HYBRID_ASSIST, .load_pct = 98.0,
        .battery = 0.0, .shore_import = 0.0, .tier = 2, .fuel = 245.0,
        .energy = 980.0, .dist = 0.0, .fpn = -1.0, .sfc = 212.5,
        .alarm = MARINE_ALARM_CRITICAL, .valid = true, .ns_fuel = 245.0,
        .ns_load = 980.0, .ns_genset = 980.0, .ns_dist = 0.0
    };
    check_decision("D-overload-critical", d, &w);
}

/* E: battery only, genset 0, not connected, load 100, soc 90, flow 0,
 * dt 3600, reset 1, speed 0.
 * mode battery_only. soc 90 > 30 -> min(150, 100) = 100 -> +100.
 * tier: load 100 <= 150, soc 90 > reserve+10=40 -> 0.
 * alarm: battery_only -> warn. fuel 0, load_energy 100, dist 0,
 * fuel_per_nm = -1, sfc = -1.
 * F: shore + genset, connected 1, shore 200, genset 500, load 500,
 * soc 90, flow 50, speed 0, dt 3600, reset 1.
 * load_pct = 50 <= 85 -> shore_genset; battery 0 (shore_genset).
 * tier 0; alarm: genset>0 and flow>0, soc>30 -> ok.
 * shore_import = 200; fuel 50; load_energy 500; genset_energy 500;
 * fuel_per_nm -1; sfc = 50*0.85*1000/500 = 85.0. */
static void test_battery_only_and_shore_genset(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;
    want_t w;

    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 0.0;
    in.load_kw = 100.0;
    in.battery_soc_pct = 90.0;
    in.fuel_flow_lph = 0.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_BATTERY_ONLY, .load_pct = 0.0, .battery = 100.0,
        .shore_import = 0.0, .tier = 0, .fuel = 0.0, .energy = 100.0,
        .dist = 0.0, .fpn = -1.0, .sfc = -1.0, .alarm = MARINE_ALARM_WARN,
        .valid = true, .ns_fuel = 0.0, .ns_load = 100.0,
        .ns_genset = 0.0, .ns_dist = 0.0
    };
    check_decision("E-battery-only", d, &w);

    marine_state_init(&state);
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 200.0;
    in.genset_kw = 500.0;
    in.load_kw = 500.0;
    in.battery_soc_pct = 90.0;
    in.fuel_flow_lph = 50.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_SHORE_GENSET, .load_pct = 50.0, .battery = 0.0,
        .shore_import = 200.0, .tier = 0, .fuel = 50.0, .energy = 500.0,
        .dist = 0.0, .fpn = -1.0, .sfc = 85.0, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 50.0, .ns_load = 500.0,
        .ns_genset = 500.0, .ns_dist = 0.0
    };
    check_decision("F-shore-genset", d, &w);
}

/* F2: genset charge headroom cap, genset 800, load 800, soc 50,
 * flow 100, dt 3600, reset 1.
 * load_pct 80 <= 85 -> genset; charge min(100, 850-800=50) = 50 ->
 * battery -50. tier 0, alarm ok. sfc = 100*0.85*1000/800 = 106.25.
 * F3: shore overload, connected 1, shore 400, genset 0, load 600,
 * soc 50, flow 0, dt 3600, reset 1.
 * mode shore; load 600 > 500, soc 50 > 30 ->
 * discharge min(150, 600-500=100) = 100.
 * tier: 500 < 600 <= 650 -> 1; alarm warn. shore_import 400. */
static void test_genset_charge_cap_and_shore_overload(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;
    want_t w;

    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 800.0;
    in.load_kw = 800.0;
    in.battery_soc_pct = 50.0;
    in.fuel_flow_lph = 100.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_GENSET, .load_pct = 80.0, .battery = -50.0,
        .shore_import = 0.0, .tier = 0, .fuel = 100.0, .energy = 800.0,
        .dist = 0.0, .fpn = -1.0, .sfc = 106.25, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 100.0, .ns_load = 800.0,
        .ns_genset = 800.0, .ns_dist = 0.0
    };
    check_decision("F2-genset-charge-cap", d, &w);

    marine_state_init(&state);
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 400.0;
    in.load_kw = 600.0;
    in.battery_soc_pct = 50.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_SHORE, .load_pct = 0.0, .battery = 100.0,
        .shore_import = 400.0, .tier = 1, .fuel = 0.0, .energy = 600.0,
        .dist = 0.0, .fpn = -1.0, .sfc = -1.0, .alarm = MARINE_ALARM_WARN,
        .valid = true, .ns_fuel = 0.0, .ns_load = 600.0,
        .ns_genset = 0.0, .ns_dist = 0.0
    };
    check_decision("F3-shore-overload-tier1", d, &w);
}

/* F4: genset flow meter suspect: genset 600 > 0, flow 0, load 600,
 * connected 0, soc 50, dt 3600, reset 1.
 * mode genset, battery -100 (charge min(100, 250)), tier 0,
 * alarm: genset>0 && flow==0 -> warn. fuel 0; sfc = 0*.../600 = 0.
 * F5: battery only with soc at reserve boundary: load 100, soc 30,
 * genset 0, not connected.
 * mode battery_only; soc <= 30 -> battery 0, tier 2, alarm critical.
 * F6: battery only soc 35 (reserve < soc <= reserve+10): load 100.
 * battery min(150, 100) = 100; tier 1 (35 <= 40), alarm warn. */
static void test_flow_sensor_and_battery_boundaries(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;
    want_t w;

    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 600.0;
    in.load_kw = 600.0;
    in.battery_soc_pct = 50.0;
    in.fuel_flow_lph = 0.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_GENSET, .load_pct = 60.0, .battery = -100.0,
        .shore_import = 0.0, .tier = 0, .fuel = 0.0, .energy = 600.0,
        .dist = 0.0, .fpn = -1.0, .sfc = 0.0, .alarm = MARINE_ALARM_WARN,
        .valid = true, .ns_fuel = 0.0, .ns_load = 600.0,
        .ns_genset = 600.0, .ns_dist = 0.0
    };
    check_decision("F4-flow-sensor-suspect", d, &w);

    marine_state_init(&state);
    in = base_input();
    in.load_kw = 100.0;
    in.battery_soc_pct = 30.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_BATTERY_ONLY, .load_pct = 0.0, .battery = 0.0,
        .shore_import = 0.0, .tier = 2, .fuel = 0.0, .energy = 100.0,
        .dist = 0.0, .fpn = -1.0, .sfc = -1.0,
        .alarm = MARINE_ALARM_CRITICAL, .valid = true, .ns_fuel = 0.0,
        .ns_load = 100.0, .ns_genset = 0.0, .ns_dist = 0.0
    };
    check_decision("F5-battery-reserve-boundary", d, &w);

    marine_state_init(&state);
    in = base_input();
    in.load_kw = 100.0;
    in.battery_soc_pct = 35.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    w = (want_t){
        .mode = MARINE_MODE_BATTERY_ONLY, .load_pct = 0.0, .battery = 100.0,
        .shore_import = 0.0, .tier = 1, .fuel = 0.0, .energy = 100.0,
        .dist = 0.0, .fpn = -1.0, .sfc = -1.0, .alarm = MARINE_ALARM_WARN,
        .valid = true, .ns_fuel = 0.0, .ns_load = 100.0,
        .ns_genset = 0.0, .ns_dist = 0.0
    };
    check_decision("F6-battery-low-warn", d, &w);
}

/* ---- Negative classes 1 and 2: bad data and out-of-range inputs ---- */
static void test_negative_data(void) {
    marine_state_t state = (marine_state_t){
        .voyage_fuel_l = 12.5, .voyage_load_energy_kwh = 34.0,
        .voyage_genset_energy_kwh = 56.0, .voyage_distance_nm = 7.5
    };
    marine_input_t in;

    /* ---- Negative class 1: bad data (quality false / NaN / Inf) ---- */
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.speed_kn = 10.0;
    in.voyage_reset = 1.0;
    in.quality_good = false;
    expect_default_fail("N1-quality-bad", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = NAN;
    in.voyage_reset = 1.0;
    expect_default_fail("N1-nan-load", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = INFINITY;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    expect_default_fail("N1-inf-shore", &state, &in);

    /* ---- Negative class 2: out-of-range inputs ---- */
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.battery_soc_pct = 101.0;
    expect_default_fail("N2-soc-101", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.speed_kn = 51.0;
    expect_default_fail("N2-speed-51", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.dt_s = 0.0;
    expect_default_fail("N2-dt-0", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.data_age_s = 61.0;
    expect_default_fail("N2-age-61", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.genset_kw = 1500.1;
    expect_default_fail("N2-genset-over-1.5-rated", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.fuel_flow_lph = 10000.1;
    expect_default_fail("N2-flow-over-10000", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = -1.0;
    in.voyage_reset = 1.0;
    expect_default_fail("N2-load-negative", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    in.shore_connected = 2.0;
    expect_default_fail("N2-connected-not-flag", &state, &in);

    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 2.0;
    expect_default_fail("N2-reset-not-flag", &state, &in);
}

/* ---- Negative classes 3 and 4: invalid config and interlock mismatch ---- */
static void test_negative_config_and_interlock(void) {
    marine_state_t state = (marine_state_t){
        .voyage_fuel_l = 12.5, .voyage_load_energy_kwh = 34.0,
        .voyage_genset_energy_kwh = 56.0, .voyage_distance_nm = 7.5
    };
    marine_input_t in;

    /* ---- Negative class 3: config invalid ---- */
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    {
        marine_decision_t dn = marine_evaluate(NULL, &state, &in);
        want_t wn = fail_want(&state);
        check_decision("N3-config-null", dn, &wn);
    }
    marine_config_t bad = marine_default_config;
    bad.genset_rated_kw = 0.0;
    expect_fail_closed("N3-rated-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.assist_load_pct = 95.0;
    bad.shed_load_pct = 95.0;
    expect_fail_closed("N3-assist-eq-shed", &bad, &state, &in);
    bad = marine_default_config;
    bad.assist_load_pct = 96.0;
    bad.shed_load_pct = 95.0;
    expect_fail_closed("N3-assist-gt-shed", &bad, &state, &in);
    bad = marine_default_config;
    bad.shore_capacity_kw = 0.0;
    expect_fail_closed("N3-shore-cap-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.soc_reserve_pct = -1.0;
    expect_fail_closed("N3-reserve-negative", &bad, &state, &in);
    bad = marine_default_config;
    bad.soc_reserve_pct = 80.0;
    bad.soc_charge_target_pct = 80.0;
    expect_fail_closed("N3-reserve-eq-target", &bad, &state, &in);
    bad = marine_default_config;
    bad.soc_charge_target_pct = 101.0;
    expect_fail_closed("N3-target-101", &bad, &state, &in);
    bad = marine_default_config;
    bad.battery_max_charge_kw = 0.0;
    expect_fail_closed("N3-max-charge-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.battery_max_discharge_kw = 0.0;
    expect_fail_closed("N3-max-discharge-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.assist_load_pct = 0.0;
    expect_fail_closed("N3-assist-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.shed_load_pct = 110.1;
    expect_fail_closed("N3-shed-over-110", &bad, &state, &in);
    bad = marine_default_config;
    bad.fuel_density_kg_per_l = 0.0;
    expect_fail_closed("N3-density-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.max_age_s = 0.0;
    expect_fail_closed("N3-max-age-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.max_dt_s = 0.0;
    expect_fail_closed("N3-max-dt-0", &bad, &state, &in);
    bad = marine_default_config;
    bad.genset_rated_kw = NAN;
    expect_fail_closed("N3-config-nan", &bad, &state, &in);
    /* Boundary config: reserve 0, target 100, assist 109 < shed 110 valid. */
    bad = marine_default_config;
    bad.soc_reserve_pct = 0.0;
    bad.soc_charge_target_pct = 100.0;
    bad.assist_load_pct = 109.0;
    bad.shed_load_pct = 110.0;
    if (!marine_config_valid(&bad)) {
        fprintf(stderr, "FAIL boundary config must be valid\n");
        failures++;
    }

    /* ---- Negative class 4: interlock inconsistencies ---- */
    in = base_input();
    in.shore_connected = 0.0;
    in.shore_kw = 10.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    expect_default_fail("N4-shore-disconnected-but-kw", &state, &in);

    in = base_input();
    in.shore_connected = 0.0;
    in.genset_kw = 0.0;
    in.fuel_flow_lph = 10.0;
    in.load_kw = 300.0;
    in.voyage_reset = 1.0;
    expect_default_fail("N4-genset-off-but-flow", &state, &in);
}

/* ---- VOYAGE_RESET clears all four then integrates this tick; ----
 * ---- two consecutive ticks accumulate. ---- */
static void test_voyage_reset_and_accumulation(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;
    want_t w;

    /* ---- VOYAGE_RESET clears all four then integrates this tick ---- */
    state = (marine_state_t){
        .voyage_fuel_l = 100.0, .voyage_load_energy_kwh = 200.0,
        .voyage_genset_energy_kwh = 300.0, .voyage_distance_nm = 400.0
    };
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 360.0;
    in.battery_soc_pct = 50.0;
    in.fuel_flow_lph = 0.0;
    in.speed_kn = 5.0;
    in.dt_s = 3600.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    /* After reset: fuel 0, load energy 360*1 = 360, genset energy 0,
     * distance 5*1 = 5. fuel_per_nm = 0/5 = 0; sfc = -1 (no genset). */
    w = (want_t){
        .mode = MARINE_MODE_SHORE, .load_pct = 0.0, .battery = -100.0,
        .shore_import = 300.0, .tier = 0, .fuel = 0.0, .energy = 360.0,
        .dist = 5.0, .fpn = 0.0, .sfc = -1.0, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 0.0, .ns_load = 360.0,
        .ns_genset = 0.0, .ns_dist = 5.0
    };
    check_decision("R-reset-clears-then-integrates", d, &w);

    /* ---- Two consecutive ticks accumulate ---- */
    marine_state_init(&state);
    in = base_input();
    in.genset_kw = 600.0;
    in.load_kw = 800.0;
    in.battery_soc_pct = 50.0;
    in.fuel_flow_lph = 150.0;
    in.speed_kn = 10.0;
    in.dt_s = 1800.0;
    in.voyage_reset = 1.0;
    d = marine_evaluate(cfg, &state, &in);
    state = d.next_state;
    /* Tick 1 (0.5 h): fuel 75, load energy 400, genset energy 300,
     * distance 5; fpn 75/5 = 15; sfc 75*0.85*1000/300 = 212.5. */
    w = (want_t){
        .mode = MARINE_MODE_GENSET, .load_pct = 60.0, .battery = -100.0,
        .shore_import = 0.0, .tier = 0, .fuel = 75.0, .energy = 400.0,
        .dist = 5.0, .fpn = 15.0, .sfc = 212.5, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 75.0, .ns_load = 400.0,
        .ns_genset = 300.0, .ns_dist = 5.0
    };
    check_decision("T-tick1", d, &w);
    in.voyage_reset = 0.0;
    d = marine_evaluate(cfg, &state, &in);
    /* Tick 2: fuel 150, load energy 800, genset energy 600, distance 10;
     * fpn 15; sfc 150*0.85*1000/600 = 212.5. */
    w = (want_t){
        .mode = MARINE_MODE_GENSET, .load_pct = 60.0, .battery = -100.0,
        .shore_import = 0.0, .tier = 0, .fuel = 150.0, .energy = 800.0,
        .dist = 10.0, .fpn = 15.0, .sfc = 212.5, .alarm = MARINE_ALARM_OK,
        .valid = true, .ns_fuel = 150.0, .ns_load = 800.0,
        .ns_genset = 600.0, .ns_dist = 10.0
    };
    check_decision("T-tick2-accumulated", d, &w);
}

/* ---- State pollution: negative / non-finite accumulator fails closed
 * and does not advance or clear (even with VOYAGE_RESET=1). ---- */
static void test_state_pollution(void) {
    const marine_config_t *cfg = &marine_default_config;
    marine_state_t state;
    marine_input_t in;
    marine_decision_t d;

    state = (marine_state_t){
        .voyage_fuel_l = -0.5, .voyage_load_energy_kwh = 34.0,
        .voyage_genset_energy_kwh = 56.0, .voyage_distance_nm = 7.5
    };
    in = base_input();
    in.shore_connected = 1.0;
    in.shore_kw = 300.0;
    in.load_kw = 300.0;
    in.speed_kn = 10.0;
    in.voyage_reset = 1.0;
    expect_default_fail("S-negative-fuel", &state, &in);

    state = (marine_state_t){
        .voyage_fuel_l = 12.5, .voyage_load_energy_kwh = 34.0,
        .voyage_genset_energy_kwh = -1.0, .voyage_distance_nm = 7.5
    };
    expect_default_fail("S-negative-genset-energy", &state, &in);

    state = (marine_state_t){
        .voyage_fuel_l = NAN, .voyage_load_energy_kwh = 34.0,
        .voyage_genset_energy_kwh = 56.0, .voyage_distance_nm = 7.5
    };
    d = marine_evaluate(cfg, &state, &in);
    if (d.valid || d.mode != MARINE_MODE_INVALID ||
        d.alarm != MARINE_ALARM_DATA_INVALID || d.fuel_per_nm != -1.0 ||
        d.sfc_g_per_kwh != -1.0 || !isnan(d.next_state.voyage_fuel_l)) {
        fprintf(stderr, "FAIL S-nan-state: expected fail-closed unchanged "
                        "state, got valid=%d mode=%s alarm=%s\n",
                d.valid ? 1 : 0, marine_mode_name(d.mode),
                marine_alarm_name(d.alarm));
        failures++;
    }
}

int main(void) {
    test_defaults();
    test_genset_normal_and_shore_charge();
    test_hybrid_assist_and_overload();
    test_battery_only_and_shore_genset();
    test_genset_charge_cap_and_shore_overload();
    test_flow_sensor_and_battery_boundaries();
    test_negative_data();
    test_negative_config_and_interlock();
    test_voyage_reset_and_accumulation();
    test_state_pollution();

    if (failures) {
        fprintf(stderr, "marine-pack tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("marine-pack tests: PASS\n");
    return 0;
}
