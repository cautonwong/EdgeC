/* hvac-coldchain-pack hand-checked host test. Every expected value below is
 * derived by hand from the spec (never from the implementation output).
 *
 * Default config: 4 zones; zones 1-2 chilled [2, 8] degC (mid 5),
 * zones 3-4 frozen [-25, -18] degC (mid -21.5), hysteresis 0.5 degC;
 * SAT [12, 18] degC, reset span 3 degC; DCV CO2 [600, 1200] ppm ->
 * damper [10, 100] %; excursion alarm 300 s; economy enter CO2 <= 800 ppm
 * and load_dev <= 0.5 degC, exit CO2 >= 1000 ppm or load_dev >= 1.5 degC;
 * max age 60 s; max dt 600 s; SAFE recovery 2 valid ticks.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 *       hvac_coldchain.c hvac_coldchain_test.c -lm
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "hvac_coldchain.h"

static int failures;

typedef struct {
    double zone_states[4];
    int worst_index;
    double worst_state;
    double excursion_s;
    double sat;
    double damper;
    hvac_mode_t mode;
    hvac_alarm_t alarm;
    bool valid;
    hvac_reason_t reason;
} want_t;

static bool near_tol(double a, double b, double tol) {
    return fabs(a - b) <= tol;
}

static want_t invalid_want(double sat, double damper, hvac_reason_t reason) {
    want_t w;
    memset(&w, 0, sizeof(w));
    w.mode = HVAC_MODE_SAFE;
    w.alarm = HVAC_ALARM_DATA_INVALID;
    w.valid = false;
    w.reason = reason;
    w.sat = sat;
    w.damper = damper;
    return w;
}

static void check_decision(const char *name, hvac_decision_t d,
                           const want_t *w, double tol) {
    int bad = 0;
    for (int i = 0; i < 4; i++) {
        if (!near_tol((double)d.zone_states[i], w->zone_states[i], 0.0)) {
            bad = 1;
        }
    }
    if (d.zone_worst_index != w->worst_index) bad = 1;
    if (!near_tol((double)d.zone_worst_state, w->worst_state, 0.0)) bad = 1;
    if (!near_tol(d.excursion_s, w->excursion_s, tol)) bad = 1;
    if (!near_tol(d.sat_setpoint_c, w->sat, tol)) bad = 1;
    if (!near_tol(d.damper_pct, w->damper, tol)) bad = 1;
    if (d.ahu_mode != w->mode) bad = 1;
    if (d.alarm != w->alarm) bad = 1;
    if (d.valid != w->valid) bad = 1;
    if (d.reason != w->reason) bad = 1;
    if (!bad) return;
    fprintf(stderr,
            "FAIL %s: got zs=(%d,%d,%d,%d) worst=%d/%s exc=%.6f sat=%.6f "
            "damper=%.6f mode=%s alarm=%s valid=%d reason=%s; want "
            "zs=(%.0f,%.0f,%.0f,%.0f) worst=%d/%.0f exc=%.6f sat=%.6f "
            "damper=%.6f mode=%s alarm=%s valid=%d reason=%s\n",
            name, (int)d.zone_states[0], (int)d.zone_states[1],
            (int)d.zone_states[2], (int)d.zone_states[3],
            d.zone_worst_index, hvac_zone_state_name(d.zone_worst_state),
            d.excursion_s, d.sat_setpoint_c, d.damper_pct,
            hvac_mode_name(d.ahu_mode), hvac_alarm_name(d.alarm),
            d.valid ? 1 : 0, hvac_reason_name(d.reason),
            w->zone_states[0], w->zone_states[1], w->zone_states[2],
            w->zone_states[3], w->worst_index, w->worst_state,
            w->excursion_s, w->sat, w->damper, hvac_mode_name(w->mode),
            hvac_alarm_name(w->alarm), w->valid ? 1 : 0,
            hvac_reason_name(w->reason));
    failures++;
}

static void check_bool(const char *name, bool got, bool want) {
    if (got == want) return;
    fprintf(stderr, "FAIL %s: got %d want %d\n", name, got ? 1 : 0,
            want ? 1 : 0);
    failures++;
}

static void check_double(const char *name, double got, double want,
                         double tol) {
    if (near_tol(got, want, tol)) return;
    fprintf(stderr, "FAIL %s: got %.9f want %.9f\n", name, got, want);
    failures++;
}

static void check_int(const char *name, int got, int want) {
    if (got == want) return;
    fprintf(stderr, "FAIL %s: got %d want %d\n", name, got, want);
    failures++;
}

/* All zones at their band midpoint, CO2 900, return air 5 degC, dt 100 s. */
static hvac_input_t base_input(void) {
    hvac_input_t in;
    memset(&in, 0, sizeof(in));
    in.zone_temp_c[0] = 5.0;
    in.zone_temp_c[1] = 5.0;
    in.zone_temp_c[2] = -21.5;
    in.zone_temp_c[3] = -21.5;
    in.co2_ppm = 900.0;
    in.return_air_temp_c = 5.0;
    in.dt_s = 100.0;
    in.data_age_s = 0.0;
    in.quality_good = true;
    return in;
}

/* ------------------------------------------------------------------ */
/* 1. Normal in-band adjudication, SAT reset endpoints/midpoint, DCV
 *    endpoints/midpoint, economy hysteresis.                          */
/* ------------------------------------------------------------------ */
static void test_normal_and_controls(void) {
    const hvac_config_t *cfg = &hvac_default_config;
    hvac_state_t st;
    hvac_state_init(&st);
    check_bool("default config valid", hvac_config_valid(cfg), true);
    check_bool("initial state valid", hvac_state_valid(&st), true);

    /* t1: all zones at mid -> hottest_dev = 0 -> SAT = sat_max 18.
     * CO2 900 midway 600..1200 -> damper = 10 + (100-10)*(900-600)/
     * (1200-600) = 10 + 90*0.5 = 55. CO2 900 > 800 so economy does not
     * enter -> NORMAL. All in band; deviation ties at 0 -> worst idx 0. */
    hvac_input_t in = base_input();
    hvac_decision_t d = hvac_evaluate(cfg, &st, &in);
    want_t w;
    memset(&w, 0, sizeof(w));
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 0.0;
    w.sat = 18.0;
    w.damper = 55.0;
    w.mode = HVAC_MODE_NORMAL;
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;
    check_decision("normal t1 all-mid", d, &w, 1e-9);
    st = d.next_state;

    /* t2: zone1 6.5 -> hottest_dev = 6.5 - 5 = 1.5 -> SAT = 18 - 6 *
     * (1.5/3) = 15.0. Still in band (2..8). Return air 6.5 gives
     * load_dev 1.5; CO2 900 > 800 -> economy stays false -> NORMAL.
     * Worst deviation (midpoint-dev not used): zone1 dev = max(6.5-8,
     * 2-6.5) = -1.5, zone2 = -3, frozen = -3.5 -> idx 0 in_band. */
    in = base_input();
    in.zone_temp_c[0] = 6.5;
    in.return_air_temp_c = 6.5;
    d = hvac_evaluate(cfg, &st, &in);
    w.sat = 15.0;
    w.damper = 55.0;
    check_decision("normal t2 sat midpoint", d, &w, 1e-9);
    st = d.next_state;

    /* t3: zone1 = 8.0 exactly at high edge -> still in band (entry requires
     * temp > high). hottest_dev = 3.0 -> ratio 1 -> SAT = sat_min 12.0. */
    in = base_input();
    in.zone_temp_c[0] = 8.0;
    in.return_air_temp_c = 8.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.sat = 12.0;
    w.damper = 55.0;
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 0.0;
    check_decision("normal t3 sat min at band edge", d, &w, 1e-9);
    st = d.next_state;

    /* t4: CO2 600 at low endpoint -> damper 10; temps all mid ->
     * hottest_dev 0 -> SAT 18. load_dev = 0 <= 0.5 and CO2 600 <= 800
     * enters ECONOMY. */
    in = base_input();
    in.co2_ppm = 600.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.sat = 18.0;
    w.damper = 10.0;
    w.mode = HVAC_MODE_ECONOMY;
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 0.0;
    check_decision("normal t4 economy dcv low", d, &w, 1e-9);
    st = d.next_state;

    /* t5: CO2 1500 > 1200 -> damper clamped 100; CO2 >= 1000 exits
     * ECONOMY -> NORMAL. */
    in = base_input();
    in.co2_ppm = 1500.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.damper = 100.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("normal t5 dcv high clamp", d, &w, 1e-9);
    st = d.next_state;

    /* t6: CO2 800 exactly -> economy enters (<=800), damper =
     * 10 + 90*(800-600)/600 = 10 + 30 = 40. */
    in = base_input();
    in.co2_ppm = 800.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.damper = 40.0;
    w.mode = HVAC_MODE_ECONOMY;
    check_decision("normal t6 economy enter edge", d, &w, 1e-9);
    st = d.next_state;

    /* t7: CO2 900 is inside the hysteresis band (800, 1000): economy
     * stays active; damper 55. */
    in = base_input();
    in.co2_ppm = 900.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.damper = 55.0;
    w.mode = HVAC_MODE_ECONOMY;
    check_decision("normal t7 economy hold", d, &w, 1e-9);
    st = d.next_state;

    /* t8: load_dev = 6.0 - 5.0 = 1.0, inside hysteresis (0.5, 1.5):
     * economy holds even though CO2 900 would not enter from scratch;
     * SAT = 18 - 6*(1/3) = 16.0. Zone1 still in band, worst idx 0. */
    in = base_input();
    in.zone_temp_c[0] = 6.0;
    in.return_air_temp_c = 6.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.sat = 16.0;
    w.damper = 55.0;
    w.mode = HVAC_MODE_ECONOMY;
    check_decision("normal t8 economy load hold", d, &w, 1e-9);
    st = d.next_state;

    /* t9: load_dev = 6.5 - 5.0 = 1.5 >= exit 1.5 -> economy exits ->
     * NORMAL; SAT = 15.0. */
    in = base_input();
    in.zone_temp_c[0] = 6.5;
    in.return_air_temp_c = 6.5;
    d = hvac_evaluate(cfg, &st, &in);
    w.sat = 15.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("normal t9 economy exit load", d, &w, 1e-9);
    st = d.next_state;
}

/* ------------------------------------------------------------------ */
/* 2. Zone state hysteresis, excursion accumulation, continuous reset,
 *    alarm timeout, multi-zone worst selection.                      */
/* ------------------------------------------------------------------ */
static void test_excursion_alarm_hysteresis(void) {
    const hvac_config_t *cfg = &hvac_default_config;
    hvac_state_t st;
    hvac_state_init(&st);
    want_t w;
    memset(&w, 0, sizeof(w));
    w.worst_index = 0;
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;

    /* t1: 8.0 exactly high edge -> in band, no excursion. */
    hvac_input_t in = base_input();
    in.zone_temp_c[0] = 8.0;
    in.return_air_temp_c = 8.0;
    hvac_decision_t d = hvac_evaluate(cfg, &st, &in);
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 0.0;
    w.sat = 12.0;
    w.damper = 55.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("exc t1 band edge", d, &w, 1e-9);
    st = d.next_state;

    /* t2: 8.1 > high -> HIGH. dt 100 -> cumulative 100, continuous 100.
     * SAT: hottest_dev = 3.1 -> clamp 1 -> 12.0. */
    in = base_input();
    in.zone_temp_c[0] = 8.1;
    in.return_air_temp_c = 8.1;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_HIGH;
    w.worst_state = HVAC_ZONE_HIGH;
    w.excursion_s = 100.0;
    w.sat = 12.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("exc t2 enter high", d, &w, 1e-9);
    st = d.next_state;
    check_double("exc t2 continuous", st.continuous_excursion_s[0], 100.0,
                 1e-9);

    /* t3: 7.6 is still >= high - hyst = 7.5 -> stays HIGH. excursion 200.
     * SAT = 18 - 6*(2.6/3) = 18 - 5.2 = 12.8. */
    in = base_input();
    in.zone_temp_c[0] = 7.6;
    in.return_air_temp_c = 7.6;
    d = hvac_evaluate(cfg, &st, &in);
    w.worst_state = HVAC_ZONE_HIGH;
    w.excursion_s = 200.0;
    w.sat = 12.8;
    check_decision("exc t3 high hysteresis hold", d, &w, 1e-6);
    st = d.next_state;
    check_double("exc t3 continuous", st.continuous_excursion_s[0], 200.0,
                 1e-9);

    /* t4: 7.4 < 7.5 -> leaves HIGH to IN_BAND (>= low 2). continuous
     * resets to 0; cumulative stays 200. SAT = 18 - 6*(2.4/3) = 13.2. */
    in = base_input();
    in.zone_temp_c[0] = 7.4;
    in.return_air_temp_c = 7.4;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_IN_BAND;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 200.0;
    w.sat = 13.2;
    check_decision("exc t4 high hysteresis exit", d, &w, 1e-6);
    st = d.next_state;
    check_double("exc t4 continuous reset",
                 st.continuous_excursion_s[0], 0.0, 1e-9);
    check_double("exc t4 cumulative kept", st.excursion_s[0], 200.0, 1e-9);

    /* t5: 1.9 < low 2 -> LOW. continuous restarts at 100 (< alarm 300),
     * cumulative 300. Worst is LOW (dev = 2 - 1.9 = 0.1). Hottest zone is
     * zone2 at mid (dev 0) so hottest_dev = 0 -> SAT 18. */
    in = base_input();
    in.zone_temp_c[0] = 1.9;
    in.return_air_temp_c = 1.9;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_LOW;
    w.worst_state = HVAC_ZONE_LOW;
    w.excursion_s = 300.0;
    w.sat = 18.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("exc t5 enter low", d, &w, 1e-9);
    st = d.next_state;
    check_double("exc t5 continuous restart",
                 st.continuous_excursion_s[0], 100.0, 1e-9);

    /* t6: 1.6 <= low + hyst 2.5 -> stays LOW; continuous 200, cumulative
     * 400; still below 300 continuous -> NORMAL. */
    in = base_input();
    in.zone_temp_c[0] = 1.6;
    in.return_air_temp_c = 1.6;
    d = hvac_evaluate(cfg, &st, &in);
    w.excursion_s = 400.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("exc t6 low hold", d, &w, 1e-9);
    st = d.next_state;

    /* t7: continuous reaches 300 >= 300 -> ALARM latched; cumulative 500. */
    in = base_input();
    in.zone_temp_c[0] = 1.6;
    in.return_air_temp_c = 1.6;
    d = hvac_evaluate(cfg, &st, &in);
    w.excursion_s = 500.0;
    w.mode = HVAC_MODE_ALARM;
    w.alarm = HVAC_ALARM_EXCURSION;
    check_decision("exc t7 alarm timeout", d, &w, 1e-9);
    check_bool("exc t7 alarm latch", d.next_state.alarm_active, true);
    st = d.next_state;

    /* t8: 2.4 <= low + hyst 2.5 -> stays LOW (hysteresis hold), continuous
     * 400, cumulative 600, ALARM stays. */
    in = base_input();
    in.zone_temp_c[0] = 2.4;
    in.return_air_temp_c = 2.4;
    d = hvac_evaluate(cfg, &st, &in);
    w.excursion_s = 600.0;
    w.mode = HVAC_MODE_ALARM;
    w.alarm = HVAC_ALARM_EXCURSION;
    check_decision("exc t8 low hysteresis hold alarm", d, &w, 1e-9);
    st = d.next_state;

    /* t9: 2.6 > 2.5 -> IN_BAND; all zones in band -> alarm clears ->
     * NORMAL. Cumulative keeps 600. Worst idx 0 (dev -0.6 beats -3 and
     * -3.5). SAT: hottest_dev = zone2 0 -> 18. */
    in = base_input();
    in.zone_temp_c[0] = 2.6;
    in.return_air_temp_c = 2.6;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_IN_BAND;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 600.0;
    w.sat = 18.0;
    w.mode = HVAC_MODE_NORMAL;
    w.alarm = HVAC_ALARM_OK;
    check_decision("exc t9 leave low clear alarm", d, &w, 1e-9);
    check_bool("exc t9 alarm cleared", d.next_state.alarm_active, false);
    st = d.next_state;
}

static void test_multi_zone_worst_and_alarm(void) {
    const hvac_config_t *cfg = &hvac_default_config;
    hvac_state_t st;
    hvac_state_init(&st);
    want_t w;
    memset(&w, 0, sizeof(w));
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;
    w.sat = 12.0;
    w.damper = 55.0;

    /* t1: zone1 = zone2 = 9.0 (both HIGH), dt 50. Out-of-band dev:
     * zone1 = 9-8 = 1.0, zone2 = 1.0 -> tie lowest idx 0. Excursions
     * {50, 50, 0, 0}; worst excursion_s = 50. */
    hvac_input_t in = base_input();
    in.zone_temp_c[0] = 9.0;
    in.zone_temp_c[1] = 9.0;
    in.return_air_temp_c = 9.0;
    in.dt_s = 50.0;
    hvac_decision_t d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_HIGH;
    w.zone_states[1] = HVAC_ZONE_HIGH;
    w.zone_states[2] = HVAC_ZONE_IN_BAND;
    w.zone_states[3] = HVAC_ZONE_IN_BAND;
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_HIGH;
    w.excursion_s = 50.0;
    w.mode = HVAC_MODE_NORMAL;
    check_decision("multi t1 tie lowest index", d, &w, 1e-9);
    st = d.next_state;

    /* t2: zone2 9.8 (dev 1.8 > zone1 1.0) -> worst idx 1. Excursions
     * {100, 100, 0, 0}. */
    in.zone_temp_c[0] = 9.0;
    in.zone_temp_c[1] = 9.8;
    in.return_air_temp_c = 9.8;
    d = hvac_evaluate(cfg, &st, &in);
    w.worst_index = 1;
    w.excursion_s = 100.0;
    check_decision("multi t2 worst moves to zone2", d, &w, 1e-9);
    st = d.next_state;

    /* t3: frozen zone3 -17.0 > high -18 -> HIGH (dev 1.0 vs zone2 1.8).
     * dt 200: excursions {300, 300, 200, 0}; zone1 and zone2 continuous
     * reach 50+50+200 = 300 >= 300 -> alarm triggers here. */
    in.zone_temp_c[0] = 9.0;
    in.zone_temp_c[1] = 9.8;
    in.zone_temp_c[2] = -17.0;
    in.dt_s = 200.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[2] = HVAC_ZONE_HIGH;
    w.worst_index = 1;
    w.worst_state = HVAC_ZONE_HIGH;
    w.excursion_s = 300.0;
    w.mode = HVAC_MODE_ALARM;
    w.alarm = HVAC_ALARM_EXCURSION;
    check_decision("multi t3 alarm at 300 s continuous", d, &w, 1e-9);
    st = d.next_state;
    check_double("multi t3 zone1 cumulative", st.excursion_s[0], 300.0,
                 1e-9);
    check_double("multi t3 zone2 cumulative", st.excursion_s[1], 300.0,
                 1e-9);
    check_double("multi t3 zone3 cumulative", st.excursion_s[2], 200.0,
                 1e-9);

    /* t4: dt 100, zone1 7.0 & zone2 7.0 leave HIGH (< 7.5) -> IN_BAND,
     * cumulative kept {300, 300, 300, 0}, continuous 0. zone3 -17 still
     * HIGH (-17 >= high - hyst = -18.5), continuous 300 -> worst idx 2
     * HIGH dev 1.0; alarm stays active -> ALARM. */
    in.zone_temp_c[0] = 7.0;
    in.zone_temp_c[1] = 7.0;
    in.zone_temp_c[2] = -17.0;
    in.dt_s = 100.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_IN_BAND;
    w.zone_states[1] = HVAC_ZONE_IN_BAND;
    w.worst_index = 2;
    w.worst_state = HVAC_ZONE_HIGH;
    w.excursion_s = 300.0;
    w.mode = HVAC_MODE_ALARM;
    w.alarm = HVAC_ALARM_EXCURSION;
    check_decision("multi t4 only frozen zone remains high", d, &w, 1e-9);
    st = d.next_state;
    check_double("multi t4 zone1 cumulative", st.excursion_s[0], 300.0,
                 1e-9);
    check_double("multi t4 zone2 cumulative", st.excursion_s[1], 300.0,
                 1e-9);

    /* t5: dt 50, zone3 -19.0 < high - hyst = -18.5 -> IN_BAND; all in
     * band -> alarm clears -> NORMAL. zone3 cumulative stays 300.
     * Deviations: zone1 7.0 -> max(-1,-5) = -1; zone2 same -1; zone3
     * -19.0 -> max(-1,-6) = -1; zone4 mid -> -3.5. Three-way tie at -1
     * -> lowest idx 0, state IN_BAND, excursion_s = zone1 cumulative =
     * 300. hottest_dev = -19.0 - (-21.5) = 2.5 -> SAT = 18 - 6*(2.5/3)
     * = 13.0. */
    in.zone_temp_c[0] = 7.0;
    in.zone_temp_c[1] = 7.0;
    in.zone_temp_c[2] = -19.0;
    in.dt_s = 50.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[2] = HVAC_ZONE_IN_BAND;
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 300.0;
    w.sat = 13.0;
    w.mode = HVAC_MODE_NORMAL;
    w.alarm = HVAC_ALARM_OK;
    check_decision("multi t5 clear alarm tie-break", d, &w, 1e-9);
    check_double("multi t5 zone3 cumulative", d.next_state.excursion_s[2],
                 300.0, 1e-9);
}

/* ------------------------------------------------------------------ */
/* 3. SAFE fail-closed: every dirty/disconnected class preserves state
 *    (zone states, excursions, economy latch).                         */
/* ------------------------------------------------------------------ */
static void check_safe_preserve(const char *name, hvac_decision_t d,
                                const hvac_state_t *before,
                                hvac_reason_t reason) {
    want_t w = invalid_want(15.0, 10.0, reason);
    w.zone_states[0] = HVAC_ZONE_LOW;
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_LOW;
    w.excursion_s = 100.0;
    check_decision(name, d, &w, 1e-9);
    check_bool(name, hvac_state_valid(&d.next_state), true);
    check_int(name, (int)d.next_state.mode, (int)HVAC_MODE_SAFE);
    check_int(name, (int)d.next_state.recovery_count, 0);
    check_int(name, (int)d.next_state.zone_state[0], (int)HVAC_ZONE_LOW);
    check_double(name, d.next_state.excursion_s[0], 100.0, 1e-9);
    check_double(name, d.next_state.continuous_excursion_s[0], 100.0,
                 1e-9);
    check_bool(name, d.next_state.economy_active, true);
    check_bool(name, d.next_state.alarm_active, false);
    check_bool(name, d.next_state.magic == before->magic, true);
}

static void test_safe_fail_closed(void) {
    const hvac_config_t *cfg = &hvac_default_config;
    hvac_state_t st;
    hvac_state_init(&st);
    want_t w;
    memset(&w, 0, sizeof(w));
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.excursion_s = 0.0;
    w.sat = 18.0;
    w.damper = 10.0;
    w.mode = HVAC_MODE_ECONOMY;
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;

    /* step1: all mid, CO2 600 -> ECONOMY (economy latch true). */
    hvac_input_t in = base_input();
    in.co2_ppm = 600.0;
    hvac_decision_t d = hvac_evaluate(cfg, &st, &in);
    check_decision("safe setup step1 economy", d, &w, 1e-9);
    st = d.next_state;

    /* step2: zone1 1.0 < low 2 -> LOW; dt 100 -> excursion 100. Hottest
     * zone is zone2 at mid (dev 0), return air 5 -> load_dev 0; CO2 600
     * -> economy holds -> ECONOMY. SAT 18, damper 10. */
    in = base_input();
    in.zone_temp_c[0] = 1.0;
    in.return_air_temp_c = 5.0;
    in.co2_ppm = 600.0;
    d = hvac_evaluate(cfg, &st, &in);
    w.zone_states[0] = HVAC_ZONE_LOW;
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_LOW;
    w.excursion_s = 100.0;
    check_decision("safe setup step2 low excursion", d, &w, 1e-9);
    st = d.next_state;
    check_bool("safe setup economy latch", st.economy_active, true);

    /* Every dirty/disconnected input variant must fail closed to SAFE
     * with SAT midpoint 15, damper_min 10, valid=false and state kept. */
    hvac_input_t bad = base_input();
    bad.zone_temp_c[0] = 1.0;
    bad.co2_ppm = 600.0;

    /* (a) broken link: quality bad / read failure represented as
     * quality_good=false. */
    hvac_input_t b = bad;
    b.quality_good = false;
    check_safe_preserve("safe quality_bad", hvac_evaluate(cfg, &st, &b),
                        &st, HVAC_REASON_QUALITY);

    /* (b) broken link: stale sample age > max_age 60. */
    b = bad;
    b.data_age_s = 60.1;
    check_safe_preserve("safe stale", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_STALE);

    /* (c) dirty data: NaN / Inf / out-of-range temperatures. */
    b = bad;
    b.zone_temp_c[0] = NAN;
    check_safe_preserve("safe nan temp", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.zone_temp_c[1] = INFINITY;
    check_safe_preserve("safe inf temp", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.zone_temp_c[2] = 151.0;
    check_safe_preserve("safe temp high", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.zone_temp_c[3] = -101.0;
    check_safe_preserve("safe temp low", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.return_air_temp_c = NAN;
    check_safe_preserve("safe return nan", hvac_evaluate(cfg, &st, &b),
                        &st, HVAC_REASON_RANGE);

    /* (d) dirty data: CO2 negative / NaN / above plausibility bound. */
    b = bad;
    b.co2_ppm = -1.0;
    check_safe_preserve("safe co2 negative", hvac_evaluate(cfg, &st, &b),
                        &st, HVAC_REASON_RANGE);
    b = bad;
    b.co2_ppm = NAN;
    check_safe_preserve("safe co2 nan", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.co2_ppm = 10001.0;
    check_safe_preserve("safe co2 huge", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);

    /* (e) dirty data: dt negative / zero / too large / NaN; age negative. */
    b = bad;
    b.dt_s = -1.0;
    check_safe_preserve("safe dt negative", hvac_evaluate(cfg, &st, &b),
                        &st, HVAC_REASON_RANGE);
    b = bad;
    b.dt_s = 0.0;
    check_safe_preserve("safe dt zero", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.dt_s = 600.1;
    check_safe_preserve("safe dt too large", hvac_evaluate(cfg, &st, &b),
                        &st, HVAC_REASON_RANGE);
    b = bad;
    b.dt_s = NAN;
    check_safe_preserve("safe dt nan", hvac_evaluate(cfg, &st, &b), &st,
                        HVAC_REASON_RANGE);
    b = bad;
    b.data_age_s = -0.1;
    check_safe_preserve("safe age negative", hvac_evaluate(cfg, &st, &b),
                        &st, HVAC_REASON_RANGE);

    /* The original state passed to each call was never mutated. */
    check_double("safe state unmutated", st.excursion_s[0], 100.0, 1e-9);
    check_int("safe state mode unmutated", (int)st.mode,
              (int)HVAC_MODE_ECONOMY);
    check_int("safe state recovery unmutated", (int)st.recovery_count, 0);
}

/* ------------------------------------------------------------------ */
/* 4. SAFE recovery: requires N consecutive valid ticks; recovery ticks
 *    do not advance state; the threshold tick evaluates normally.    */
/* ------------------------------------------------------------------ */
static void test_safe_recovery(void) {
    const hvac_config_t *cfg = &hvac_default_config;
    hvac_state_t st;
    hvac_state_init(&st);
    want_t w;
    memset(&w, 0, sizeof(w));
    w.worst_index = 0;
    w.worst_state = HVAC_ZONE_IN_BAND;
    w.sat = 18.0;
    w.damper = 10.0;
    w.mode = HVAC_MODE_ECONOMY;
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;

    /* Create state with economy latch and 100 s LOW excursion on zone1. */
    hvac_input_t in = base_input();
    in.co2_ppm = 600.0;
    hvac_decision_t d = hvac_evaluate(cfg, &st, &in);
    st = d.next_state;
    in = base_input();
    in.zone_temp_c[0] = 1.0;
    in.co2_ppm = 600.0;
    d = hvac_evaluate(cfg, &st, &in);
    st = d.next_state;

    /* Bad-quality tick -> SAFE, recovery 0. */
    hvac_input_t bad = in;
    bad.quality_good = false;
    d = hvac_evaluate(cfg, &st, &bad);
    w.excursion_s = 100.0;
    w.zone_states[0] = HVAC_ZONE_LOW;
    w.worst_state = HVAC_ZONE_LOW;
    w.mode = HVAC_MODE_SAFE;
    w.alarm = HVAC_ALARM_DATA_INVALID;
    w.valid = false;
    w.reason = HVAC_REASON_QUALITY;
    w.sat = 15.0;
    w.damper = 10.0;
    check_decision("recovery enter safe", d, &w, 1e-9);
    hvac_state_t safe = d.next_state;
    check_int("recovery enter count", (int)safe.recovery_count, 0);

    /* Recovery tick 1 (valid data, still LOW): count 1 < 2 -> stay SAFE,
     * reason safe_recovering; zone state and excursion are NOT advanced
     * (still LOW / 100 s, not 200 s). */
    d = hvac_evaluate(cfg, &safe, &in);
    w.mode = HVAC_MODE_SAFE;
    w.alarm = HVAC_ALARM_DATA_INVALID;
    w.valid = false;
    w.reason = HVAC_REASON_SAFE_RECOVERING;
    check_decision("recovery tick 1", d, &w, 1e-9);
    check_int("recovery tick 1 count", (int)d.next_state.recovery_count, 1);
    check_int("recovery tick 1 zone not advanced",
              (int)d.next_state.zone_state[0], (int)HVAC_ZONE_LOW);
    check_double("recovery tick 1 excursion not advanced",
                 d.next_state.excursion_s[0], 100.0, 1e-9);
    check_bool("recovery tick 1 economy kept", d.next_state.economy_active,
               true);
    hvac_state_t recovering = d.next_state;

    /* An invalid tick during recovery resets the consecutive count to 0. */
    w.reason = HVAC_REASON_QUALITY;
    d = hvac_evaluate(cfg, &recovering, &bad);
    check_decision("recovery interrupted by bad", d, &w, 1e-9);
    check_int("recovery interrupted count", (int)d.next_state.recovery_count,
              0);
    check_double("recovery interrupted excursion",
                 d.next_state.excursion_s[0], 100.0, 1e-9);
    recovering = d.next_state;

    /* Recovery tick 1 again -> still SAFE, count 1. */
    d = hvac_evaluate(cfg, &recovering, &in);
    w.reason = HVAC_REASON_SAFE_RECOVERING;
    check_decision("recovery restart tick 1", d, &w, 1e-9);
    check_int("recovery restart count", (int)d.next_state.recovery_count, 1);
    recovering = d.next_state;

    /* Recovery tick 2 (threshold 2 reached): exits SAFE and evaluates.
     * zone1 1.0 stays LOW; excursion 100 + 100 = 200, continuous 100 +
     * 100 = 200 < 300; economy still true (hottest zone zone2 mid dev 0,
     * return air 5 -> load_dev 0, CO2 600) -> ECONOMY, valid=true.
     * SAT 18, damper 10, worst idx 0 LOW, excursion_s 200. */
    d = hvac_evaluate(cfg, &recovering, &in);
    w.mode = HVAC_MODE_ECONOMY;
    w.alarm = HVAC_ALARM_OK;
    w.valid = true;
    w.reason = HVAC_REASON_OK;
    w.excursion_s = 200.0;
    w.sat = 18.0;
    check_decision("recovery tick 2 exits safe", d, &w, 1e-9);
    check_int("recovery exit mode stored", (int)d.next_state.mode,
              (int)HVAC_MODE_ECONOMY);
    check_int("recovery exit count", (int)d.next_state.recovery_count, 0);
    check_double("recovery exit cumulative", d.next_state.excursion_s[0],
                 200.0, 1e-9);

    /* safe_recovery_ticks = 1: the first valid tick already exits SAFE. */
    hvac_config_t fast = hvac_default_config;
    fast.safe_recovery_ticks = 1u;
    check_bool("fast config valid", hvac_config_valid(&fast), true);
    d = hvac_evaluate(&fast, &safe, &in);
    check_int("recovery 1-tick mode", (int)d.ahu_mode, (int)HVAC_MODE_ECONOMY);
    check_bool("recovery 1-tick valid", d.valid, true);
    check_int("recovery 1-tick reason", (int)d.reason, (int)HVAC_REASON_OK);
    check_double("recovery 1-tick excursion", d.excursion_s, 200.0, 1e-9);
}

/* ------------------------------------------------------------------ */
/* 5. Argument / uninitialised / tampered state / invalid config
 *    fail-closed (over-privilege equivalents at core layer).          */
/* ------------------------------------------------------------------ */
static void test_config_and_arg_fail_closed(void) {
    const hvac_config_t *cfg = &hvac_default_config;
    hvac_state_t st;
    hvac_state_init(&st);
    /* Give state a nonzero excursion so preservation is observable. */
    st.excursion_s[0] = 42.0;
    st.continuous_excursion_s[0] = 10.0;
    st.zone_state[0] = HVAC_ZONE_HIGH;
    st.economy_active = true;

    hvac_input_t in = base_input();

    /* NULL state / input. */
    hvac_decision_t d = hvac_evaluate(cfg, NULL, &in);
    check_int("arg null state mode", (int)d.ahu_mode, (int)HVAC_MODE_SAFE);
    check_bool("arg null state valid", d.valid, false);
    check_int("arg null state reason", (int)d.reason, (int)HVAC_REASON_ARG);
    check_bool("arg null state alarm", d.alarm == HVAC_ALARM_DATA_INVALID,
               true);
    check_double("arg null state sat sentinel", d.sat_setpoint_c, -1.0, 0.0);
    check_double("arg null state damper sentinel", d.damper_pct, -1.0, 0.0);
    check_bool("arg null state next invalid",
               hvac_state_valid(&d.next_state), false);

    d = hvac_evaluate(cfg, &st, NULL);
    check_int("arg null input mode", (int)d.ahu_mode, (int)HVAC_MODE_SAFE);
    check_int("arg null input reason", (int)d.reason, (int)HVAC_REASON_ARG);
    check_double("arg null input sat sentinel", d.sat_setpoint_c, -1.0, 0.0);
    check_double("arg null input damper sentinel", d.damper_pct, -1.0, 0.0);
    check_int("arg null input zone preserved", (int)d.next_state.zone_state[0],
              (int)HVAC_ZONE_HIGH);
    check_double("arg null input excursion preserved",
                 d.next_state.excursion_s[0], 42.0, 1e-9);
    check_int("arg null input mode stored", (int)d.next_state.mode,
              (int)HVAC_MODE_SAFE);
    check_int("arg null input recovery", (int)d.next_state.recovery_count, 0);

    /* NULL config. */
    d = hvac_evaluate(NULL, &st, &in);
    check_int("arg null config mode", (int)d.ahu_mode, (int)HVAC_MODE_SAFE);
    check_int("arg null config reason", (int)d.reason,
              (int)HVAC_REASON_CONFIG);
    check_double("arg null config sat sentinel", d.sat_setpoint_c, -1.0, 0.0);
    check_int("arg null config zone preserved", (int)d.next_state.zone_state[0],
              (int)HVAC_ZONE_HIGH);

    /* Uninitialised (zeroed) state -> ARG, not silently treated as init. */
    hvac_state_t zero;
    memset(&zero, 0, sizeof(zero));
    check_bool("zero state invalid", hvac_state_valid(&zero), false);
    d = hvac_evaluate(cfg, &zero, &in);
    check_int("arg uninit mode", (int)d.ahu_mode, (int)HVAC_MODE_SAFE);
    check_int("arg uninit reason", (int)d.reason, (int)HVAC_REASON_ARG);
    check_bool("arg uninit valid", d.valid, false);
    check_bool("arg uninit next stays invalid",
               hvac_state_valid(&d.next_state), false);
    check_double("arg uninit sat sentinel", d.sat_setpoint_c, -1.0, 0.0);

    /* Tampered states. */
    hvac_state_t t = st;
    t.magic = 0x12345678u;
    d = hvac_evaluate(cfg, &t, &in);
    check_int("arg bad magic", (int)d.reason, (int)HVAC_REASON_ARG);

    t = st;
    t.zone_state[2] = (hvac_zone_state_t)7;
    d = hvac_evaluate(cfg, &t, &in);
    check_int("arg bad zone enum", (int)d.reason, (int)HVAC_REASON_ARG);

    t = st;
    t.mode = (hvac_mode_t)9;
    d = hvac_evaluate(cfg, &t, &in);
    check_int("arg bad mode enum", (int)d.reason, (int)HVAC_REASON_ARG);

    t = st;
    t.excursion_s[1] = -1.0;
    d = hvac_evaluate(cfg, &t, &in);
    check_int("arg negative excursion", (int)d.reason, (int)HVAC_REASON_ARG);

    t = st;
    t.excursion_s[1] = 5.0;
    t.continuous_excursion_s[1] = 6.0;
    d = hvac_evaluate(cfg, &t, &in);
    check_int("arg continuous > cumulative", (int)d.reason,
              (int)HVAC_REASON_ARG);

    t = st;
    t.excursion_s[1] = NAN;
    d = hvac_evaluate(cfg, &t, &in);
    check_int("arg nan state", (int)d.reason, (int)HVAC_REASON_ARG);

    /* Invalid configs (inverted / missing bands, etc.) -> CONFIG, state
     * preserved. */
    hvac_config_t cfg_cases[23];
    const char *cfg_names[23];
    for (int i = 0; i < 23; i++) {
        cfg_cases[i] = hvac_default_config;
    }
    cfg_names[0] = "cfg low==high";
    cfg_cases[0].zone_low_c[0] = 8.0;
    cfg_names[1] = "cfg low>high";
    cfg_cases[1].zone_low_c[0] = 9.0;
    cfg_names[2] = "cfg hyst too large";
    cfg_cases[2].zone_hyst_c[0] = 3.0;
    cfg_names[3] = "cfg hyst negative";
    cfg_cases[3].zone_hyst_c[0] = -0.1;
    cfg_names[4] = "cfg sat_min==sat_max";
    cfg_cases[4].sat_min_c = 18.0;
    cfg_names[5] = "cfg sat_min>sat_max";
    cfg_cases[5].sat_min_c = 19.0;
    cfg_names[6] = "cfg sat span zero";
    cfg_cases[6].sat_reset_span_c = 0.0;
    cfg_names[7] = "cfg co2 inverted";
    cfg_cases[7].co2_low_ppm = 1201.0;
    cfg_names[8] = "cfg co2 negative low";
    cfg_cases[8].co2_low_ppm = -1.0;
    cfg_names[9] = "cfg damper inverted";
    cfg_cases[9].damper_min_pct = 100.0;
    cfg_names[10] = "cfg damper over 100";
    cfg_cases[10].damper_max_pct = 101.0;
    cfg_names[11] = "cfg damper negative min";
    cfg_cases[11].damper_min_pct = -1.0;
    cfg_names[12] = "cfg alarm timeout zero";
    cfg_cases[12].excursion_alarm_s = 0.0;
    cfg_names[13] = "cfg economy co2 inverted";
    cfg_cases[13].economy_co2_enter_ppm = 1000.0;
    cfg_names[14] = "cfg economy dev inverted";
    cfg_cases[14].economy_dev_enter_c = 1.5;
    cfg_names[15] = "cfg max age zero";
    cfg_cases[15].max_age_s = 0.0;
    cfg_names[16] = "cfg max dt zero";
    cfg_cases[16].max_dt_s = 0.0;
    cfg_names[17] = "cfg zone count zero";
    cfg_cases[17].zone_count = 0u;
    cfg_names[18] = "cfg zone count five";
    cfg_cases[18].zone_count = 5u;
    cfg_names[19] = "cfg recovery zero";
    cfg_cases[19].safe_recovery_ticks = 0u;
    cfg_names[20] = "cfg recovery huge";
    cfg_cases[20].safe_recovery_ticks = 1001u;
    cfg_names[21] = "cfg nan scalar";
    cfg_cases[21].sat_min_c = NAN;
    cfg_names[22] = "cfg inf zone";
    cfg_cases[22].zone_high_c[1] = INFINITY;
    for (int i = 0; i < 23; i++) {
        hvac_config_t c = cfg_cases[i];
        check_bool(cfg_names[i], hvac_config_valid(&c), false);
        d = hvac_evaluate(&c, &st, &in);
        check_int(cfg_names[i], (int)d.ahu_mode, (int)HVAC_MODE_SAFE);
        check_int(cfg_names[i], (int)d.reason, (int)HVAC_REASON_CONFIG);
        check_bool(cfg_names[i], d.valid, false);
        check_double(cfg_names[i], d.sat_setpoint_c, -1.0, 0.0);
        check_double(cfg_names[i], d.damper_pct, -1.0, 0.0);
        check_int(cfg_names[i], (int)d.next_state.zone_state[0],
                  (int)HVAC_ZONE_HIGH);
        check_double(cfg_names[i], d.next_state.excursion_s[0], 42.0,
                     1e-9);
        check_int(cfg_names[i], (int)d.next_state.mode,
                  (int)HVAC_MODE_SAFE);
        check_int(cfg_names[i], (int)d.next_state.recovery_count, 0);
    }

    /* Valid boundary configs accepted: recovery 1 and 1000, zone_count 1. */
    hvac_config_t c = hvac_default_config;
    c.safe_recovery_ticks = 1u;
    check_bool("cfg recovery 1 valid", hvac_config_valid(&c), true);
    c.safe_recovery_ticks = 1000u;
    check_bool("cfg recovery 1000 valid", hvac_config_valid(&c), true);
    c = hvac_default_config;
    c.zone_count = 1u;
    check_bool("cfg zone count 1 valid", hvac_config_valid(&c), true);

    /* Zone beyond zone_count is ignored (config for unused zone may be
     * unset) and its input is not validated. */
    c = hvac_default_config;
    c.zone_count = 2u;
    c.zone_low_c[2] = 7.0;
    c.zone_high_c[2] = 3.0; /* inverted unused zone */
    check_bool("cfg unused zone ignored", hvac_config_valid(&c), true);
    hvac_state_init(&st);
    hvac_input_t two = base_input();
    two.zone_temp_c[2] = NAN; /* unused zone input ignored */
    d = hvac_evaluate(&c, &st, &two);
    check_bool("unused zone input ignored valid", d.valid, true);
    check_int("unused zone input ignored reason", (int)d.reason,
              (int)HVAC_REASON_OK);
    check_int("unused zone state stays in_band", (int)d.zone_states[2],
              (int)HVAC_ZONE_IN_BAND);
}

int main(void) {
    test_normal_and_controls();
    test_excursion_alarm_hysteresis();
    test_multi_zone_worst_and_alarm();
    test_safe_fail_closed();
    test_safe_recovery();
    test_config_and_arg_fail_closed();
    if (failures) {
        fprintf(stderr, "hvac-coldchain-pack test: %d failure(s)\n",
                failures);
        return 1;
    }
    printf("hvac-coldchain-pack test: all checks passed\n");
    return 0;
}
