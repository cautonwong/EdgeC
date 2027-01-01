/* irrigation-pack hand-checked host test (no SDK, no heap).
 *
 * All expected values below are derived by hand from the spec in
 * irrigation.h, never copied from implementation output.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror irrigation.c irrigation_test.c \
 *       -o /tmp/irrigation_test && /tmp/irrigation_test
 *
 * Scenarios:
 *   A  threshold confirm + hysteresis stop (single zone)
 *   B  rotation: lowest moisture, ring cursor tie-break, start caps
 *   C  rain skip + forecast skip + frost force stop
 *   D  PV gate pause/restart, energy & water hand accounting
 *   E  max_run forced stop + re-confirm; daily volume cap + new_day
 *   N1 sensor bad value (invalid / out of range / jump / all bad / recovery)
 *   N2 drought misjudgement guards (confirm, rain skip, no-rise latch)
 *   N3 pump fault degradation + single-zone valve fault isolation
 *   N4 config errors + invalid inputs leave state/output untouched
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "irrigation.h"

static int g_failures;
static int g_assertions;

static void expect_i64(const char *name, int64_t got, int64_t want) {
    g_assertions++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %lld want %lld\n", name,
                (long long)got, (long long)want);
        g_failures++;
    }
}

static void expect_u32(const char *name, uint32_t got, uint32_t want) {
    g_assertions++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got 0x%x want 0x%x\n", name, got, want);
        g_failures++;
    }
}

static void expect_bool(const char *name, bool got, bool want) {
    g_assertions++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %d want %d\n", name, got ? 1 : 0,
                want ? 1 : 0);
        g_failures++;
    }
}

static void expect_status(const char *name, irrigation_status_t got,
                          irrigation_status_t want) {
    g_assertions++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %s want %s\n", name,
                irrigation_status_name(got), irrigation_status_name(want));
        g_failures++;
    }
}

/* Valid single-zone baseline; scenarios override fields as needed. */
static irrigation_config_t config_base(void) {
    irrigation_config_t c;
    memset(&c, 0, sizeof(c));
    c.zone_count = 1;
    c.start_moisture_dp = 300;
    c.stop_moisture_dp = 600;
    c.confirm_ticks = 1;
    c.max_concurrent = 1;
    c.max_starts_per_tick = 1;
    c.min_on_s = 0;
    c.min_off_s = 0;
    c.max_run_s = 100000;
    c.daily_volume_cap_l = 1000000;
    c.flow_l_per_min = 10;
    c.rain_skip_dmm = 0;
    c.frost_temp_dc = -500;
    c.pump_rated_w = 1000;
    c.pv_min_w = 500;
    c.grid_assist = true;
    c.no_rise_timeout_s = 100000;
    c.no_rise_min_dp = 0;
    c.max_jump_dp = 2000;
    return c;
}

static irrigation_input_t make_input(int64_t dt, int32_t m0, int32_t m1,
                                     int32_t m2, uint32_t valid) {
    irrigation_input_t in;
    memset(&in, 0, sizeof(in));
    in.dt_s = dt;
    in.moisture_dp[0] = m0;
    in.moisture_dp[1] = m1;
    in.moisture_dp[2] = m2;
    in.valid_mask = valid;
    in.pump_fault = false;
    in.rain_dmm_tick = 0;
    in.air_temp_dc = 250; /* 25.0 C, above frost */
    in.pv_power_w = 1000; /* above pv_min_w 500 */
    in.forecast_rain = false;
    return in;
}

/* ------------------------------------------------------------------ */
/* A: threshold + confirm + hysteresis stop.                            */
/* cfg: 1 zone, start 300, stop 600, confirm_ticks 2, dt 10, flow 10.  */
/* t1 m=250: confirm 1 < 2 -> no demand, valve 0.                       */
/* t2 m=240: confirm 2 -> demand latch, start -> valve 1, run_s 10,     */
/*           vol_num 10*10=100 -> 1 L.                                  */
/* t3 m=400 (start..stop): confirm cleared, demand retained -> valve 1, */
/*           run_s 20, vol 200/60=3 L.                                  */
/* t4 m=599: still < stop, demand retained -> valve 1, run_s 30.        */
/* t5 m=600 >= stop: demand cleared, normal stop (min_on 0) -> valve 0. */
static void scenario_a(void) {
    irrigation_config_t cfg = config_base();
    cfg.confirm_ticks = 2;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("A init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(10, 250, 0, 0, 1);
    expect_status("A t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("A t1 valve", out.valve_mask, 0);
    expect_bool("A t1 pump", out.pump_on, false);
    expect_u32("A t1 demand", out.demand_mask, 0);
    expect_i64("A t1 confirm", out.zones[0].dry_confirm, 1);

    in = make_input(10, 240, 0, 0, 1);
    expect_status("A t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("A t2 valve", out.valve_mask, 1);
    expect_bool("A t2 pump", out.pump_on, true);
    expect_u32("A t2 demand", out.demand_mask, 1);
    expect_i64("A t2 run_s", out.zones[0].run_s, 10);
    expect_i64("A t2 volume", out.volume_total_l, 1);

    in = make_input(10, 400, 0, 0, 1);
    expect_status("A t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("A t3 valve", out.valve_mask, 1);
    expect_u32("A t3 demand", out.demand_mask, 1);
    expect_i64("A t3 confirm", out.zones[0].dry_confirm, 0);
    expect_i64("A t3 run_s", out.zones[0].run_s, 20);
    expect_i64("A t3 volume", out.volume_total_l, 3);

    in = make_input(10, 599, 0, 0, 1);
    expect_status("A t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("A t4 valve", out.valve_mask, 1);
    expect_i64("A t4 run_s", out.zones[0].run_s, 30);

    in = make_input(10, 600, 0, 0, 1);
    expect_status("A t5", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("A t5 valve", out.valve_mask, 0);
    expect_bool("A t5 pump", out.pump_on, false);
    expect_u32("A t5 demand", out.demand_mask, 0);
    expect_i64("A t5 run_s", out.zones[0].run_s, 0);
    expect_i64("A t5 volume", out.zones[0].volume_today_l, 5);
}

/* ------------------------------------------------------------------ */
/* B: rotation scheduling.                                              */
/* B1: 3 zones, max_concurrent 1, max_starts_per_tick 1, confirm 1.    */
/* t1 m={100,200,250}: lowest zone0 starts, cursor 0->1.               */
/* t2 m={600,200,250}: zone0 demand cleared -> stops; zone1 (200)      */
/*    beats zone2 (250) -> starts, cursor ->2, valve=bit1=2.           */
/* t3 m={200,600,200}: zone1 stops; zone0/zone2 tie at 200, cursor=2   */
/*    so zone2 is nearer -> starts, cursor ->0, valve=bit2=4.          */
/* t4 m={200,200,600}: zone2 stops; zone0/zone1 tie at 200, cursor=0   */
/*    so zone0 starts, cursor ->1, valve=bit0=1.                       */
/* B2: 3 zones, max_concurrent 3, max_starts_per_tick 1.               */
/* t1 all dry -> only zone0 starts (valve 1, running 1).               */
/* t2 still dry -> zone1 starts (valve 3, running 2).                  */
static void scenario_b(void) {
    irrigation_config_t cfg = config_base();
    cfg.zone_count = 3;
    cfg.max_concurrent = 1;
    cfg.max_starts_per_tick = 1;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("B1 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(10, 100, 200, 250, 7);
    expect_status("B1 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("B1 t1 valve", out.valve_mask, 1);
    expect_u32("B1 t1 demand", out.demand_mask, 7);
    expect_i64("B1 t1 running", out.running_count, 1);

    in = make_input(10, 600, 200, 250, 7);
    expect_status("B1 t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("B1 t2 valve", out.valve_mask, 2);
    expect_u32("B1 t2 demand", out.demand_mask, 6);
    expect_i64("B1 t2 running", out.running_count, 1);

    in = make_input(10, 200, 600, 200, 7);
    expect_status("B1 t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("B1 t3 valve", out.valve_mask, 4);
    expect_u32("B1 t3 demand", out.demand_mask, 5);
    expect_i64("B1 t3 running", out.running_count, 1);

    in = make_input(10, 200, 200, 600, 7);
    expect_status("B1 t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("B1 t4 valve", out.valve_mask, 1);
    expect_u32("B1 t4 demand", out.demand_mask, 3);
    expect_i64("B1 t4 running", out.running_count, 1);

    cfg = config_base();
    cfg.zone_count = 3;
    cfg.max_concurrent = 3;
    cfg.max_starts_per_tick = 1;
    expect_status("B2 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    in = make_input(10, 100, 200, 250, 7);
    expect_status("B2 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("B2 t1 valve", out.valve_mask, 1);
    expect_i64("B2 t1 running", out.running_count, 1);
    expect_bool("B2 t1 pump", out.pump_on, true);

    in = make_input(10, 100, 200, 250, 7);
    expect_status("B2 t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("B2 t2 valve", out.valve_mask, 3);
    expect_i64("B2 t2 running", out.running_count, 2);
    expect_u32("B2 t2 demand", out.demand_mask, 7);
}

/* ------------------------------------------------------------------ */
/* C: rain skip + forecast skip + frost forced stop.                    */
/* cfg: 1 zone, confirm 1, rain_skip 50 dmm, frost 20 dc, dt 10.       */
/* t1: rain 30 -> rain_today 30 < 50, m=100 -> starts, valve 1.        */
/* t2: rain 20 -> rain_today 50 >= 50; already running continues,       */
/*     valve stays 1.                                                   */
/* t3: m=650 >= stop -> demand cleared, stops; rain skip irrelevant.   */
/* t4: m=100 dry but rain_today 50 skips new start -> valve 0.         */
/* new_day: rain cleared.                                               */
/* t5: forecast_rain -> no start, valve 0, demand 1.                   */
/* t6: forecast clear -> starts, valve 1.                               */
/* t7: air 20 <= frost 20 while running -> forced stop, demand kept,   */
/*     valve 0, pump 0; off_s 10.                                       */
/* t8: air 21, m=100 -> restarts, valve 1.                              */
/* Volume: t1 100/60=1 L, t2 200/60=3 L, then frozen at 3 L until t8.   */
static void scenario_c(void) {
    irrigation_config_t cfg = config_base();
    cfg.rain_skip_dmm = 50;
    cfg.frost_temp_dc = 20;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("C init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(10, 100, 0, 0, 1);
    in.rain_dmm_tick = 30;
    expect_status("C t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t1 valve", out.valve_mask, 1);
    expect_i64("C t1 rain", out.rain_today_dmm, 30);

    in = make_input(10, 100, 0, 0, 1);
    in.rain_dmm_tick = 20;
    expect_status("C t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t2 valve", out.valve_mask, 1);
    expect_i64("C t2 rain", out.rain_today_dmm, 50);

    in = make_input(10, 650, 0, 0, 1);
    expect_status("C t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t3 valve", out.valve_mask, 0);
    expect_u32("C t3 demand", out.demand_mask, 0);
    expect_i64("C t3 volume", out.zones[0].volume_today_l, 3);

    in = make_input(10, 100, 0, 0, 1);
    expect_status("C t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t4 valve", out.valve_mask, 0);
    expect_u32("C t4 demand", out.demand_mask, 1);
    expect_i64("C t4 volume", out.zones[0].volume_today_l, 3);

    irrigation_new_day(&st);

    in = make_input(10, 100, 0, 0, 1);
    in.forecast_rain = true;
    expect_status("C t5", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t5 valve", out.valve_mask, 0);
    expect_u32("C t5 demand", out.demand_mask, 1);
    expect_i64("C t5 rain", out.rain_today_dmm, 0);

    in = make_input(10, 100, 0, 0, 1);
    expect_status("C t6", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t6 valve", out.valve_mask, 1);
    expect_bool("C t6 pump", out.pump_on, true);

    in = make_input(10, 100, 0, 0, 1);
    in.air_temp_dc = 20;
    expect_status("C t7", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t7 valve", out.valve_mask, 0);
    expect_bool("C t7 pump", out.pump_on, false);
    expect_u32("C t7 demand", out.demand_mask, 1);
    expect_i64("C t7 off_s", out.zones[0].off_s, 10);
    expect_u32("C t7 alarm", out.alarm_mask, 0);
    expect_u32("C t7 degraded", out.degraded_mask, 0);

    in = make_input(10, 100, 0, 0, 1);
    in.air_temp_dc = 21;
    expect_status("C t8", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("C t8 valve", out.valve_mask, 1);
    expect_bool("C t8 pump", out.pump_on, true);
}

/* ------------------------------------------------------------------ */
/* D: PV gate pause/restart and energy/water hand accounting.           */
/* D1: pump_rated 1000 W, pv_min 600 W, grid_assist false, flow 60 L/m, */
/*     dt 3600 s, pv_min 600, confirm 1, m=100.                        */
/* t1 pv 700: gate open, starts; pv_used=min(700,1000)=700,            */
/*    grid_used=300; pv Wh = 700*3600/3600=700; grid=300;              */
/*    vol = 60*3600/60 = 3600 L.                                        */
/* t2 pv 500 (<600): pause -> valve 0, paused_mask 1, demand 1,        */
/*    pump 0; energy/volume unchanged; off_s=3600.                     */
/* t3 pv 900: gate open, off_s 3600 >= min_off 0 -> restarts;          */
/*    pv += 900*3600/3600 -> 1600 Wh; grid += 100 -> 400 Wh;           */
/*    vol += 3600 -> 7200 L.                                            */
/* D2: same with min_off_s=7200: t2 pause off_s=3600; t3 gate open but */
/*    off_s 3600 < 7200 -> stays paused (valve 0, paused 1, energy     */
/*    unchanged), end off_s=7200; t4 restarts (valve 1, paused 0).     */
/* D3: grid_assist true with pv 0: gate open; dt 1800, flow 60:        */
/*    pv_used 0, grid_used 1000 -> grid Wh 1000*1800/3600=500;         */
/*    pv Wh 0; vol = 60*1800/60 = 1800 L.                              */
static void scenario_d(void) {
    irrigation_config_t cfg = config_base();
    cfg.flow_l_per_min = 60;
    cfg.max_run_s = 1000000;
    cfg.no_rise_timeout_s = 1000000;
    cfg.pump_rated_w = 1000;
    cfg.pv_min_w = 600;
    cfg.grid_assist = false;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("D1 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 700;
    expect_status("D1 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D1 t1 valve", out.valve_mask, 1);
    expect_bool("D1 t1 pump", out.pump_on, true);
    expect_i64("D1 t1 pv Wh", out.pv_energy_wh, 700);
    expect_i64("D1 t1 grid Wh", out.grid_energy_wh, 300);
    expect_i64("D1 t1 volume", out.volume_total_l, 3600);
    expect_i64("D1 t1 run_s", out.zones[0].run_s, 3600);

    in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 500;
    expect_status("D1 t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D1 t2 valve", out.valve_mask, 0);
    expect_bool("D1 t2 pump", out.pump_on, false);
    expect_u32("D1 t2 paused", out.paused_mask, 1);
    expect_u32("D1 t2 demand", out.demand_mask, 1);
    expect_i64("D1 t2 pv Wh", out.pv_energy_wh, 700);
    expect_i64("D1 t2 grid Wh", out.grid_energy_wh, 300);
    expect_i64("D1 t2 volume", out.volume_total_l, 3600);
    expect_i64("D1 t2 off_s", out.zones[0].off_s, 3600);

    in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 900;
    expect_status("D1 t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D1 t3 valve", out.valve_mask, 1);
    expect_u32("D1 t3 paused", out.paused_mask, 0);
    expect_bool("D1 t3 pump", out.pump_on, true);
    expect_i64("D1 t3 pv Wh", out.pv_energy_wh, 1600);
    expect_i64("D1 t3 grid Wh", out.grid_energy_wh, 400);
    expect_i64("D1 t3 volume", out.volume_total_l, 7200);

    cfg.min_off_s = 7200;
    expect_status("D2 init", irrigation_init(&st, &cfg), IRRIGATION_OK);
    in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 700;
    expect_status("D2 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D2 t1 valve", out.valve_mask, 1);
    in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 500;
    expect_status("D2 t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D2 t2 paused", out.paused_mask, 1);
    expect_i64("D2 t2 off_s", out.zones[0].off_s, 3600);
    in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 900;
    expect_status("D2 t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D2 t3 valve", out.valve_mask, 0);
    expect_u32("D2 t3 paused", out.paused_mask, 1);
    expect_i64("D2 t3 pv Wh", out.pv_energy_wh, 700);
    expect_i64("D2 t3 off_s", out.zones[0].off_s, 7200);
    in = make_input(3600, 100, 0, 0, 1);
    in.pv_power_w = 900;
    expect_status("D2 t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D2 t4 valve", out.valve_mask, 1);
    expect_u32("D2 t4 paused", out.paused_mask, 0);
    expect_i64("D2 t4 pv Wh", out.pv_energy_wh, 1600);

    cfg = config_base();
    cfg.flow_l_per_min = 60;
    cfg.max_run_s = 1000000;
    cfg.no_rise_timeout_s = 1000000;
    cfg.pump_rated_w = 1000;
    cfg.pv_min_w = 600;
    cfg.grid_assist = true;
    expect_status("D3 init", irrigation_init(&st, &cfg), IRRIGATION_OK);
    in = make_input(1800, 100, 0, 0, 1);
    in.pv_power_w = 0;
    expect_status("D3 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("D3 t1 valve", out.valve_mask, 1);
    expect_bool("D3 t1 pump", out.pump_on, true);
    expect_i64("D3 t1 pv Wh", out.pv_energy_wh, 0);
    expect_i64("D3 t1 grid Wh", out.grid_energy_wh, 500);
    expect_i64("D3 t1 volume", out.volume_total_l, 1800);
}

/* ------------------------------------------------------------------ */
/* E: max_run forced stop + re-confirm; volume cap + new_day.            */
/* E1 cfg: confirm 2, max_run 100 s, flow 60 L/m, dt 20, cap 1000 L.   */
/* t1 m=100: confirm 1 -> no start.                                    */
/* t2: confirm 2 -> demand, start; run_s 20, vol 1200/60=20 L.         */
/* t3..t6: runs; run_s 40/60/80/100, vol 40/60/80/100 L.               */
/* t7: run_s 100 >= max_run 100 -> forced stop, demand clear, confirm  */
/*     clear, alarm_episodes 1, alarm_mask 1, valve 0, pump 0.         */
/* t8 m=100: confirm 1 < 2 -> no start (must re-confirm), alarm 0.     */
/* t9: confirm 2 -> demand, starts again (valve 1), episodes stays 1.  */
/* E2 cfg: confirm 1, cap 100 L, flow 60 L/m, dt 20, max_run 100000,   */
/*     pv_min_w 0, grid_assist true, pv_power 0.                       */
/* t1..t5: runs, vol climbs 20/40/60/80/100 L; grid Ws accumulates     */
/*     5 * 1000 * 20 = 100000 -> grid_energy_wh 27 (floor).            */
/* t6: vol 100 >= cap -> stop, blocked, alarm_episodes 1, valve 0,     */
/*     alarm/blocked bit 1; pump 0 so energy stays 27 Wh.              */
/* t7: blocked persists, no start.                                     */
/* new_day: clears volume/blocked/latch/episodes but NOT energy.       */
/* t8: demand retained -> starts; vol_today 1200/60=20 L; grid Ws      */
/*     100000+20000=120000 -> 33 Wh.                                   */
static void scenario_e(void) {
    irrigation_config_t cfg = config_base();
    cfg.confirm_ticks = 2;
    cfg.max_run_s = 100;
    cfg.daily_volume_cap_l = 1000;
    cfg.flow_l_per_min = 60;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("E1 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(20, 100, 0, 0, 1);
    expect_status("E1 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E1 t1 valve", out.valve_mask, 0);

    for (int step = 2; step <= 6; step++) {
        in = make_input(20, 100, 0, 0, 1);
        expect_status("E1 run", irrigation_tick(&st, &in, &out),
                      IRRIGATION_OK);
        expect_u32("E1 running valve", out.valve_mask, 1);
        expect_i64("E1 run_s", out.zones[0].run_s, (int64_t)(step - 1) * 20);
        expect_i64("E1 volume", out.volume_total_l,
                   (int64_t)(step - 1) * 20);
    }

    in = make_input(20, 100, 0, 0, 1);
    expect_status("E1 t7", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E1 t7 valve", out.valve_mask, 0);
    expect_bool("E1 t7 pump", out.pump_on, false);
    expect_u32("E1 t7 demand", out.demand_mask, 0);
    expect_u32("E1 t7 alarm", out.alarm_mask, 1);
    expect_u32("E1 t7 degraded", out.degraded_mask, 0);
    expect_u32("E1 t7 episodes", out.zones[0].alarm_episodes, 1);
    expect_i64("E1 t7 confirm", out.zones[0].dry_confirm, 0);

    in = make_input(20, 100, 0, 0, 1);
    expect_status("E1 t8", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E1 t8 valve", out.valve_mask, 0);
    expect_u32("E1 t8 alarm", out.alarm_mask, 0);
    expect_i64("E1 t8 confirm", out.zones[0].dry_confirm, 1);

    in = make_input(20, 100, 0, 0, 1);
    expect_status("E1 t9", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E1 t9 valve", out.valve_mask, 1);
    expect_u32("E1 t9 demand", out.demand_mask, 1);
    expect_u32("E1 t9 episodes", out.zones[0].alarm_episodes, 1);

    cfg = config_base();
    cfg.daily_volume_cap_l = 100;
    cfg.flow_l_per_min = 60;
    cfg.pv_min_w = 0;
    cfg.grid_assist = true;
    expect_status("E2 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    for (int step = 1; step <= 5; step++) {
        in = make_input(20, 100, 0, 0, 1);
        in.pv_power_w = 0;
        expect_status("E2 run", irrigation_tick(&st, &in, &out),
                      IRRIGATION_OK);
        expect_u32("E2 running valve", out.valve_mask, 1);
        expect_i64("E2 volume", out.volume_total_l, (int64_t)step * 20);
    }
    expect_i64("E2 t5 grid Wh", out.grid_energy_wh, 27);

    in = make_input(20, 100, 0, 0, 1);
    in.pv_power_w = 0;
    expect_status("E2 t6", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E2 t6 valve", out.valve_mask, 0);
    expect_bool("E2 t6 pump", out.pump_on, false);
    expect_u32("E2 t6 blocked", out.blocked_mask, 1);
    expect_u32("E2 t6 alarm", out.alarm_mask, 1);
    expect_u32("E2 t6 episodes", out.zones[0].alarm_episodes, 1);
    expect_i64("E2 t6 volume", out.volume_total_l, 100);
    expect_i64("E2 t6 grid Wh", out.grid_energy_wh, 27);

    in = make_input(20, 100, 0, 0, 1);
    in.pv_power_w = 0;
    expect_status("E2 t7", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E2 t7 valve", out.valve_mask, 0);
    expect_u32("E2 t7 blocked", out.blocked_mask, 1);
    expect_u32("E2 t7 alarm", out.alarm_mask, 1);

    irrigation_new_day(&st);

    in = make_input(20, 100, 0, 0, 1);
    in.pv_power_w = 0;
    expect_status("E2 t8", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("E2 t8 valve", out.valve_mask, 1);
    expect_u32("E2 t8 blocked", out.blocked_mask, 0);
    expect_u32("E2 t8 alarm", out.alarm_mask, 0);
    expect_u32("E2 t8 episodes", out.zones[0].alarm_episodes, 0);
    expect_i64("E2 t8 volume", out.volume_total_l, 20);
    expect_i64("E2 t8 grid Wh", out.grid_energy_wh, 33);
}

/* ------------------------------------------------------------------ */
/* N1: sensor bad values (invalid / out of range / jump / all bad).     */
/* cfg: 2 zones, confirm 1, max_concurrent 2, max_starts 2, max_jump    */
/*     200, dt 10, flow 10, m={100,150}.                               */
/* t1: both start, valve 3, pump 1.                                    */
/* t2: valid_mask 2 (zone0 invalid) -> zone0 valve off, demand cleared, */
/*     sensor_bad+degraded bit0, bad_s 10, prev stays 100; zone1 runs  */
/*     -> valve 2, pump 1.                                             */
/* t3: zone0 -1 (out of range; diff from prev 100 is 101 <= 200) ->    */
/*     bad again, bad_s 20, valve 2.                                   */
/* t4: zone0 100 (diff 0) -> recovers, demand->start, valve 3,         */
/*     degraded 0, bad_s still 20.                                     */
/* t5: zone0 350 (diff 250 > 200 jump) -> bad, bad_s 30, valve 2.      */
/* t6: zone0 100 -> recovers and restarts, valve 3.                    */
/* t7: valid_mask 0 -> both bad -> valve 0, pump 0 (fail-closed),      */
/*     bad_s zone0 40 / zone1 10, sensor_bad+degraded 3.               */
/* t8: both recover at 100/150 -> both start, valve 3, pump 1.         */
static void scenario_n1(void) {
    irrigation_config_t cfg = config_base();
    cfg.zone_count = 2;
    cfg.max_concurrent = 2;
    cfg.max_starts_per_tick = 2;
    cfg.max_jump_dp = 200;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("N1 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(10, 100, 150, 0, 3);
    expect_status("N1 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t1 valve", out.valve_mask, 3);
    expect_bool("N1 t1 pump", out.pump_on, true);

    in = make_input(10, 100, 150, 0, 2); /* bit0 clear: zone0 invalid */
    expect_status("N1 t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t2 valve", out.valve_mask, 2);
    expect_bool("N1 t2 pump", out.pump_on, true);
    expect_u32("N1 t2 demand", out.demand_mask, 2);
    expect_u32("N1 t2 sensor_bad", out.sensor_bad_mask, 1);
    expect_u32("N1 t2 degraded", out.degraded_mask, 1);
    expect_i64("N1 t2 bad_s", out.zones[0].bad_s, 10);

    in = make_input(10, -1, 150, 0, 3);
    expect_status("N1 t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t3 valve", out.valve_mask, 2);
    expect_u32("N1 t3 sensor_bad", out.sensor_bad_mask, 1);
    expect_i64("N1 t3 bad_s", out.zones[0].bad_s, 20);

    in = make_input(10, 100, 150, 0, 3);
    expect_status("N1 t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t4 valve", out.valve_mask, 3);
    expect_u32("N1 t4 sensor_bad", out.sensor_bad_mask, 0);
    expect_u32("N1 t4 degraded", out.degraded_mask, 0);
    expect_i64("N1 t4 bad_s", out.zones[0].bad_s, 20);

    in = make_input(10, 350, 150, 0, 3);
    expect_status("N1 t5", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t5 valve", out.valve_mask, 2);
    expect_u32("N1 t5 sensor_bad", out.sensor_bad_mask, 1);
    expect_i64("N1 t5 bad_s", out.zones[0].bad_s, 30);
    expect_i64("N1 t5 prev", out.zones[0].last_valid_moisture_dp, 100);

    in = make_input(10, 100, 150, 0, 3);
    expect_status("N1 t6", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t6 valve", out.valve_mask, 3);

    in = make_input(10, 100, 150, 0, 0);
    expect_status("N1 t7", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t7 valve", out.valve_mask, 0);
    expect_bool("N1 t7 pump", out.pump_on, false);
    expect_u32("N1 t7 sensor_bad", out.sensor_bad_mask, 3);
    expect_u32("N1 t7 degraded", out.degraded_mask, 3);
    expect_u32("N1 t7 demand", out.demand_mask, 0);
    expect_i64("N1 t7 bad_s0", out.zones[0].bad_s, 40);
    expect_i64("N1 t7 bad_s1", out.zones[1].bad_s, 10);

    in = make_input(10, 100, 150, 0, 3);
    expect_status("N1 t8", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N1 t8 valve", out.valve_mask, 3);
    expect_bool("N1 t8 pump", out.pump_on, true);
    expect_u32("N1 t8 sensor_bad", out.sensor_bad_mask, 0);
    expect_u32("N1 t8 degraded", out.degraded_mask, 0);
}

/* ------------------------------------------------------------------ */
/* N2: drought misjudgement guards.                                     */
/* N2a: confirm_ticks 3, single dry tick must not start: t1/t2 valve 0, */
/*    demand 0; t3 confirm reaches 3 -> demand + start valve 1.         */
/* N2b: rain_skip 50, rain 60 before low moisture: demand 1 but no      */
/*    start (valve 0); after new_day with no rain -> starts valve 1.    */
/* N2c: no-rise: start m=250, timeout 60 s, min_dp 20, dt 20.           */
/*    t1 start run_s 20; t2 run_s 40; t3 run_s 60; t4 start of tick     */
/*    run_s 60 >= 60 and m 250 <= start 250 + 20 -> forced stop,        */
/*    no_rise latch, degraded+alarm, episode 1, demand kept, valve 0.   */
/*    t5 latched -> no restart. new_day clears latch -> t6 restarts.    */
static void scenario_n2(void) {
    irrigation_config_t cfg = config_base();
    cfg.confirm_ticks = 3;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("N2a init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(10, 100, 0, 0, 1);
    expect_status("N2a t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2a t1 valve", out.valve_mask, 0);
    expect_u32("N2a t1 demand", out.demand_mask, 0);
    expect_status("N2a t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2a t2 valve", out.valve_mask, 0);
    expect_u32("N2a t2 demand", out.demand_mask, 0);
    expect_status("N2a t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2a t3 valve", out.valve_mask, 1);
    expect_u32("N2a t3 demand", out.demand_mask, 1);

    cfg = config_base();
    cfg.rain_skip_dmm = 50;
    expect_status("N2b init", irrigation_init(&st, &cfg), IRRIGATION_OK);
    in = make_input(10, 100, 0, 0, 1);
    in.rain_dmm_tick = 60;
    expect_status("N2b t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2b t1 valve", out.valve_mask, 0);
    expect_u32("N2b t1 demand", out.demand_mask, 1);
    irrigation_new_day(&st);
    in = make_input(10, 100, 0, 0, 1);
    expect_status("N2b t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2b t2 valve", out.valve_mask, 1);

    cfg = config_base();
    cfg.no_rise_timeout_s = 60;
    cfg.no_rise_min_dp = 20;
    cfg.flow_l_per_min = 60;
    expect_status("N2c init", irrigation_init(&st, &cfg), IRRIGATION_OK);
    in = make_input(20, 250, 0, 0, 1);
    expect_status("N2c t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2c t1 valve", out.valve_mask, 1);
    expect_i64("N2c t1 run_s", out.zones[0].run_s, 20);
    expect_status("N2c t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2c t2 valve", out.valve_mask, 1);
    expect_status("N2c t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2c t3 valve", out.valve_mask, 1);
    expect_i64("N2c t3 run_s", out.zones[0].run_s, 60);

    in = make_input(20, 250, 0, 0, 1);
    expect_status("N2c t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2c t4 valve", out.valve_mask, 0);
    expect_bool("N2c t4 pump", out.pump_on, false);
    expect_u32("N2c t4 demand", out.demand_mask, 1);
    expect_u32("N2c t4 degraded", out.degraded_mask, 1);
    expect_u32("N2c t4 alarm", out.alarm_mask, 1);
    expect_u32("N2c t4 blocked", out.blocked_mask, 0);
    expect_u32("N2c t4 episodes", out.zones[0].alarm_episodes, 1);
    expect_bool("N2c t4 no_rise", out.zones[0].no_rise_latched, true);

    expect_status("N2c t5", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2c t5 valve", out.valve_mask, 0);
    expect_u32("N2c t5 degraded", out.degraded_mask, 1);

    irrigation_new_day(&st);
    expect_status("N2c t6", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N2c t6 valve", out.valve_mask, 1);
    expect_u32("N2c t6 degraded", out.degraded_mask, 0);
    expect_u32("N2c t6 alarm", out.alarm_mask, 0);
    expect_u32("N2c t6 episodes", out.zones[0].alarm_episodes, 0);
}

/* ------------------------------------------------------------------ */
/* N3: pump fault degradation + valve fault isolation.                  */
/* cfg: 2 zones, max_concurrent 2, max_starts 2, m={100,150}, dt 10.    */
/* t1: both start valve 3, pump 1.                                     */
/* t2: pump_fault -> valve 0, pump 0, running 0, demand 3 retained,    */
/*     alarm 3, degraded 3.                                            */
/* t3: fault cleared, off_s 10 >= min_off 0 -> both restart, valve 3.  */
/* t4: valve_fault bit0 -> zone0 valve closed, degraded bit0, zone1    */
/*     keeps running: valve 2, pump 1, running 1, demand 3.            */
/* t5: fault cleared -> zone0 off_s 10 >= 0 restarts, valve 3.         */
static void scenario_n3(void) {
    irrigation_config_t cfg = config_base();
    cfg.zone_count = 2;
    cfg.max_concurrent = 2;
    cfg.max_starts_per_tick = 2;
    irrigation_state_t st;
    irrigation_output_t out;
    expect_status("N3 init", irrigation_init(&st, &cfg), IRRIGATION_OK);

    irrigation_input_t in = make_input(10, 100, 150, 0, 3);
    expect_status("N3 t1", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N3 t1 valve", out.valve_mask, 3);
    expect_bool("N3 t1 pump", out.pump_on, true);

    in = make_input(10, 100, 150, 0, 3);
    in.pump_fault = true;
    expect_status("N3 t2", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N3 t2 valve", out.valve_mask, 0);
    expect_bool("N3 t2 pump", out.pump_on, false);
    expect_i64("N3 t2 running", out.running_count, 0);
    expect_u32("N3 t2 demand", out.demand_mask, 3);
    expect_u32("N3 t2 alarm", out.alarm_mask, 3);
    expect_u32("N3 t2 degraded", out.degraded_mask, 3);

    in = make_input(10, 100, 150, 0, 3);
    expect_status("N3 t3", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N3 t3 valve", out.valve_mask, 3);
    expect_bool("N3 t3 pump", out.pump_on, true);
    expect_u32("N3 t3 alarm", out.alarm_mask, 0);
    expect_u32("N3 t3 degraded", out.degraded_mask, 0);

    in = make_input(10, 100, 150, 0, 3);
    in.valve_fault_mask = 1;
    expect_status("N3 t4", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N3 t4 valve", out.valve_mask, 2);
    expect_bool("N3 t4 pump", out.pump_on, true);
    expect_i64("N3 t4 running", out.running_count, 1);
    expect_u32("N3 t4 demand", out.demand_mask, 3);
    expect_u32("N3 t4 degraded", out.degraded_mask, 1);

    in = make_input(10, 100, 150, 0, 3);
    expect_status("N3 t5", irrigation_tick(&st, &in, &out), IRRIGATION_OK);
    expect_u32("N3 t5 valve", out.valve_mask, 3);
    expect_u32("N3 t5 degraded", out.degraded_mask, 0);
}

/* ------------------------------------------------------------------ */
/* N4: config errors and invalid inputs leave state/output untouched.   */
static void scenario_n4(void) {
    irrigation_config_t bad[24];
    for (int i = 0; i < 24; i++) bad[i] = config_base();
    bad[0].zone_count = 0;
    bad[1].zone_count = 9;
    bad[2].start_moisture_dp = 0;
    bad[3].start_moisture_dp = 600; /* == stop */
    bad[4].start_moisture_dp = 700; /* > stop */
    bad[5].stop_moisture_dp = 1001;
    bad[6].confirm_ticks = 0;
    bad[7].max_concurrent = 0;
    bad[8].max_concurrent = 2; /* > zone_count 1 */
    bad[9].max_starts_per_tick = 0;
    bad[10].max_starts_per_tick = 2;
    bad[11].min_on_s = -1;
    bad[12].min_off_s = -1;
    bad[13].max_run_s = 0;
    bad[14].daily_volume_cap_l = 0;
    bad[15].flow_l_per_min = 0;
    bad[16].rain_skip_dmm = -1;
    bad[17].pump_rated_w = 0;
    bad[18].pv_min_w = -1;
    bad[19].pv_min_w = 1001; /* > pump_rated_w 1000 */
    bad[20].no_rise_timeout_s = 0;
    bad[21].no_rise_min_dp = -1;
    bad[22].max_jump_dp = 0;
    bad[23].stop_moisture_dp = 300; /* == start */

    for (int i = 0; i < 24; i++) {
        char name[32];
        snprintf(name, sizeof(name), "N4 cfg[%d]", i);
        expect_bool(name, irrigation_config_valid(&bad[i]), false);
        irrigation_state_t st_bad;
        expect_status(name, irrigation_init(&st_bad, &bad[i]),
                      IRRIGATION_ERR_CONFIG);
        irrigation_input_t in = make_input(10, 100, 0, 0, 1);
        irrigation_output_t out_canary;
        memset(&out_canary, 0x5A, sizeof(out_canary));
        irrigation_output_t out_expect = out_canary;
        irrigation_state_t st_snap = st_bad;
        expect_status(name, irrigation_tick(&st_bad, &in, &out_canary),
                      IRRIGATION_ERR_CONFIG);
        g_assertions++;
        if (memcmp(&out_canary, &out_expect, sizeof(out_canary)) != 0 ||
            memcmp(&st_bad, &st_snap, sizeof(st_bad)) != 0) {
            fprintf(stderr, "FAIL %s: state/output modified on config error\n",
                    name);
            g_failures++;
        }
    }

    /* Extreme frost value is still a valid config (any deci-C). */
    irrigation_config_t cfg = config_base();
    cfg.frost_temp_dc = 5000;
    expect_bool("N4 frost any valid", irrigation_config_valid(&cfg), true);
    expect_bool("N4 null cfg", irrigation_config_valid(NULL), false);
    expect_bool("N4 default cfg", irrigation_config_valid(
                    &irrigation_default_config), true);

    expect_status("N4 init null state",
                  irrigation_init(NULL, &cfg), IRRIGATION_ERR_INVALID_ARG);
    irrigation_state_t st;
    expect_status("N4 init null cfg",
                  irrigation_init(&st, NULL), IRRIGATION_ERR_INVALID_ARG);

    /* Valid tick, then invalid inputs must leave state and output equal. */
    cfg = config_base();
    expect_status("N4 run init", irrigation_init(&st, &cfg), IRRIGATION_OK);
    irrigation_input_t in = make_input(10, 100, 0, 0, 1);
    irrigation_output_t out;
    expect_status("N4 run t1", irrigation_tick(&st, &in, &out),
                  IRRIGATION_OK);
    expect_u32("N4 run t1 valve", out.valve_mask, 1);

    irrigation_state_t snap_state;
    irrigation_output_t snap_out;
    memcpy(&snap_state, &st, sizeof(snap_state));
    memcpy(&snap_out, &out, sizeof(snap_out));

    irrigation_input_t bad_in = make_input(10, 100, 0, 0, 1);
    bad_in.dt_s = 0;
    expect_status("N4 dt0", irrigation_tick(&st, &bad_in, &out),
                  IRRIGATION_ERR_DT);
    g_assertions++;
    if (memcmp(&st, &snap_state, sizeof(st)) != 0 ||
        memcmp(&out, &snap_out, sizeof(out)) != 0) {
        fprintf(stderr, "FAIL N4 dt0: state/output changed\n");
        g_failures++;
    }

    bad_in = make_input(-5, 100, 0, 0, 1);
    expect_status("N4 dtneg", irrigation_tick(&st, &bad_in, &out),
                  IRRIGATION_ERR_DT);
    g_assertions++;
    if (memcmp(&st, &snap_state, sizeof(st)) != 0 ||
        memcmp(&out, &snap_out, sizeof(out)) != 0) {
        fprintf(stderr, "FAIL N4 dtneg: state/output changed\n");
        g_failures++;
    }

    bad_in = make_input(10, 100, 0, 0, 1);
    bad_in.rain_dmm_tick = -1;
    expect_status("N4 rainneg", irrigation_tick(&st, &bad_in, &out),
                  IRRIGATION_ERR_INVALID_ARG);
    g_assertions++;
    if (memcmp(&st, &snap_state, sizeof(st)) != 0 ||
        memcmp(&out, &snap_out, sizeof(out)) != 0) {
        fprintf(stderr, "FAIL N4 rainneg: state/output changed\n");
        g_failures++;
    }

    bad_in = make_input(10, 100, 0, 0, 1);
    bad_in.pv_power_w = -1;
    expect_status("N4 pvneg", irrigation_tick(&st, &bad_in, &out),
                  IRRIGATION_ERR_INVALID_ARG);
    g_assertions++;
    if (memcmp(&st, &snap_state, sizeof(st)) != 0 ||
        memcmp(&out, &snap_out, sizeof(out)) != 0) {
        fprintf(stderr, "FAIL N4 pvneg: state/output changed\n");
        g_failures++;
    }

    bad_in = make_input(10, 100, 0, 0, 1);
    expect_status("N4 tick null state",
                  irrigation_tick(NULL, &bad_in, &out),
                  IRRIGATION_ERR_INVALID_ARG);
    expect_status("N4 tick null input",
                  irrigation_tick(&st, NULL, &out),
                  IRRIGATION_ERR_INVALID_ARG);
    expect_status("N4 tick null out",
                  irrigation_tick(&st, &bad_in, NULL),
                  IRRIGATION_ERR_INVALID_ARG);
    g_assertions++;
    if (memcmp(&st, &snap_state, sizeof(st)) != 0 ||
        memcmp(&out, &snap_out, sizeof(out)) != 0) {
        fprintf(stderr, "FAIL N4 null args: state/output changed\n");
        g_failures++;
    }
}

int main(void) {
    int scenarios = 0;
    scenario_a();
    scenarios++;
    scenario_b();
    scenarios++;
    scenario_c();
    scenarios++;
    scenario_d();
    scenarios++;
    scenario_e();
    scenarios++;
    scenario_n1();
    scenarios++;
    scenario_n2();
    scenarios++;
    scenario_n3();
    scenarios++;
    scenario_n4();
    scenarios++;
    if (g_failures != 0) {
        fprintf(stderr, "FAIL irrigation-pack: %d failure(s) / %d assertions\n",
                g_failures, g_assertions);
        return 1;
    }
    printf("PASS irrigation-pack: %d scenarios, %d assertions, 0 failures\n",
           scenarios, g_assertions);
    return 0;
}
