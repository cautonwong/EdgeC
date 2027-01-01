/* coldchain-pack host test (gcc-run, pure C11, no heap, no SDK).
 *
 * All expected values below are independently hand-derived from the seed
 * specification (deci-degree C, dt seconds, FLAT eff=20, band=10, so start
 * threshold 30 and stop threshold 10 unless noted).  Nothing is copied from
 * implementation output.
 *
 * Scenario A (rotation / stagger, 4 rooms, max_running=3, max_starts=1):
 *   default cfg: setpoint=20 band=10 floor=0 alarm=80, min_on=60 min_off=60,
 *   dt=60 FLAT.
 *   tick1 temps [50,60,40,35]: all > 30 -> demand.  excess = 20/30/10/5;
 *     priority picks idx1 (30) -> mask 0b0010, starts=1.
 *   tick2 excess idx0=20, idx2=10, idx3=5 -> picks idx0 -> mask 0b0011.
 *   tick3 picks idx2 -> mask 0b0111, running=3.
 *   tick4 running=3=max_running -> starts=0, mask 0b0111.
 *   tick5 idx1 temp=5 < 10 clears demand; run_s=4*60=240 >= min_on=60;
 *     starts are selected before demand-clear stops and capacity is full at
 *     selection time, so idx3 cannot start this tick -> idx1 stops ->
 *     mask 0b0101, running=2, starts=0.
 *   tick6 capacity free -> idx3 starts -> mask 0b1101, starts=1.
 * Scenario B (tariff setpoints, 1 room):
 *   FLAT temp=15 in band 10..30 -> no demand, eff=20, no start.
 *   VALLEY eff=max(0,20-20)=0, upper=10: temp=15 > 10 -> demand -> start,
 *     eff=0.
 *   Stop at FLAT temp=5 (<10) after min_on=60 (run_s=60) -> mask 0.
 *   Wait min_off=60 through one dt=60 tick.  PEAK eff=40, band 30..50:
 *     temp=45 in band -> no new start (off_s already >= 60), eff=40.
 *     temp=55 > 50 -> demand -> start, eff=40.
 * Scenario C (defrost, 2 rooms, interval=120 duration=60 max_defer=120,
 *   dt=60, temps=20 no demand):
 *   PEAK: t1 elapsed=60 <120; t2 elapsed=120 due but overdue 0 <120 deferred;
 *     t3 elapsed=180 overdue 60 <120 deferred; t4 elapsed=240 overdue 120
 *     >=120 forced, tie both 240 -> idx0 -> defrost 0b01; t5 idx0 finishes
 *     (60s elapsed) and the PEAK finish-tick rule blocks a new back-to-back
 *     forced defrost in the same tick -> defrost 0; t6 idx1 (elapsed 360,
 *     overdue 240) forced -> defrost 0b10 (deferral not lost).
 *   FLAT: t1 el=60; t2 el=120 both due, tie -> idx0 -> 0b01; t3 idx0 finishes
 *     and idx1 (its timer kept accumulating while waiting: 180 >= 120) starts
 *     in the same tick -> 0b10; t4 idx1 finishes (60s) and idx0 el=60 <120,
 *     idx1 el=0 -> 0.
 * Scenario D (negative):
 *   D1 sensor bad: 2 rooms max_running=2 max_starts=1, dt=60 FLAT:
 *     t1 temps [90,40] -> idx0 starts (excess 60) and records excursion 60.
 *     t2 idx0 valid=0 -> forced off, sensor_bad/degraded bit0, demand cleared,
 *     excursion stays 60 (no fake increment), idx1 starts to backfill
 *     (mask 0b10, starts=1).  Out-of-range temp=999 on a 1-room instance is
 *     also bad: max_temp stays 40, excursion 0, alarm suppressed.
 *   D2 door grace: temp=90 > alarm=80, dt=60.
 *     closed: limit=300; continuous after k ticks = 60k; ticks 1..5 give
 *       60..300 (not > 300) -> no alarm; tick6 360>300 -> alarm bit set,
 *       episodes=1, excursion=360.
 *     open: limit=300+600=900; ticks 1..15 give 60..900 (not > 900) -> no
 *       alarm; tick16 960>900 -> alarm, episodes=1, excursion=960.
 *       Excursion accumulates every tick in both cases.
 *   D3 compressor fault: 2 rooms max_running=1 max_starts=1, dt=60 FLAT:
 *     t1 tie excess 20, cursor 0 -> idx0 starts (mask 0b01).
 *     t2 idx0 fault=1 -> forced off, fault/degraded bit0; idx1 backfills in
 *     the same tick (mask 0b10, starts=1).  3-room max_starts=1 variant: t2
 *     idx0 fault, idx1/idx2 ready, only idx1 starts (0b010).  All-fault
 *     2-room instance -> run_mask 0, fault/degraded 0b11.
 *   D4 config errors: band=0, max_running=0, setpoint+peak_raise>alarm,
 *     room_count=9, defrost_duration>=interval, max_starts=0, floor>setpoint,
 *     defrost_interval=0 each rejected at init.  dt=0 and invalid tariff tick
 *     return errors with state byte-identical to the pre-call snapshot;
 *     the following normal tick matches a control instance with no errors.
 * Scenario E (anti-short-cycle, 1 room, dt=30, min_on=60 min_off=60):
 *   t1 temp=50 -> start (mask 1); t2 run_s=30; t3 temp=5 clears demand and
 *   run_s=60 >= min_on -> stop (mask 0, off_s=0); t4 temp=50 demand returns,
 *   off_s=30 < 60 -> no start (mask 0); t5 off_s=60 >= 60 -> start (mask 1).
 *   Separate min_on check: start t1, temp=5 at t2 with run_s=30 < 60 keeps
 *   running (demand clear alone cannot stop early), t3 run_s=60 -> stops.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "coldchain.h"

static int g_failures;
static int g_checks;

static bool expect_true(const char *label, bool ok) {
    g_checks++;
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", label);
        g_failures++;
    }
    return ok;
}

static bool expect_i64(const char *label, int64_t got, int64_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %" PRId64 " want %" PRId64 "\n", label,
                got, want);
        g_failures++;
        return false;
    }
    return true;
}

static bool expect_i32(const char *label, int32_t got, int32_t want) {
    return expect_i64(label, (int64_t)got, (int64_t)want);
}

static bool expect_status(const char *label, coldchain_status_t got,
                          coldchain_status_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %s want %s\n", label,
                coldchain_status_name(got), coldchain_status_name(want));
        g_failures++;
        return false;
    }
    return true;
}

static coldchain_config_t default_config(void) {
    coldchain_config_t cfg;
    cfg.room_count = 4;
    cfg.setpoint_dc = 20;
    cfg.band_dc = 10;
    cfg.floor_dc = 0;
    cfg.alarm_high_dc = 80;
    cfg.precool_delta_dc = 20;
    cfg.peak_raise_dc = 20;
    cfg.max_running = 3;
    cfg.max_starts_per_tick = 1;
    cfg.min_on_s = 60;
    cfg.min_off_s = 60;
    cfg.defrost_interval_s = 3600;
    cfg.defrost_duration_s = 600;
    cfg.defrost_max_defer_s = 1800;
    cfg.alarm_delay_s = 300;
    cfg.door_grace_s = 600;
    return cfg;
}

static coldchain_room_input_t input_normal(int32_t temp_dc) {
    coldchain_room_input_t in;
    in.temp_dc = temp_dc;
    in.valid = true;
    in.door_open = false;
    in.compressor_fault = false;
    return in;
}

static void set_temps(coldchain_room_input_t *in, int n, int32_t t0,
                      int32_t t1, int32_t t2, int32_t t3) {
    int32_t vals[4] = {t0, t1, t2, t3};
    for (int i = 0; i < n; i++) in[i] = input_normal(vals[i]);
}

/* ---------------- Scenario A: rotation / stagger ------------------- */
static void test_a_rotation(void) {
    coldchain_t st;
    coldchain_config_t cfg = default_config();
    expect_status("A init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
    coldchain_room_input_t in[4];
    coldchain_output_t out;
    set_temps(in, 4, 50, 60, 40, 35);

    expect_status("A t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                          &out),
                  COLDCHAIN_OK);
    expect_i32("A t1 mask 0b0010", (int32_t)out.run_mask, 0x2);
    expect_i32("A t1 starts 1", out.starts_this_tick, 1);
    expect_i32("A t1 running 1", out.running_count, 1);
    expect_i32("A t1 eff 20", out.eff_setpoint_dc, 20);

    expect_status("A t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                          &out),
                  COLDCHAIN_OK);
    expect_i32("A t2 mask 0b0011", (int32_t)out.run_mask, 0x3);
    expect_i32("A t2 starts 1", out.starts_this_tick, 1);

    expect_status("A t3", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                          &out),
                  COLDCHAIN_OK);
    expect_i32("A t3 mask 0b0111", (int32_t)out.run_mask, 0x7);
    expect_i32("A t3 running 3", out.running_count, 3);
    expect_i32("A t3 starts 1", out.starts_this_tick, 1);

    expect_status("A t4", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                          &out),
                  COLDCHAIN_OK);
    expect_i32("A t4 mask full 0b0111", (int32_t)out.run_mask, 0x7);
    expect_i32("A t4 starts 0", out.starts_this_tick, 0);
    expect_i32("A t4 running 3", out.running_count, 3);

    in[1].temp_dc = 5; /* < stop threshold eff-band = 10 */
    expect_status("A t5", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                          &out),
                  COLDCHAIN_OK);
    expect_i32("A t5 mask 0b0101", (int32_t)out.run_mask, 0x5);
    expect_i32("A t5 starts 0", out.starts_this_tick, 0);
    expect_i32("A t5 running 2", out.running_count, 2);

    expect_status("A t6", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                          &out),
                  COLDCHAIN_OK);
    expect_i32("A t6 mask 0b1101", (int32_t)out.run_mask, 0xD);
    expect_i32("A t6 starts 1", out.starts_this_tick, 1);
    expect_i32("A t6 running 3", out.running_count, 3);
    printf("PASS scenarioA masks=0x2->0x3->0x7(full,0)->0x5->0xD\n");
}

/* ---------------- Scenario B: tariff setpoints --------------------- */
static void test_b_tariff(void) {
    coldchain_t st;
    coldchain_config_t cfg = default_config();
    cfg.room_count = 1;
    cfg.max_running = 1;
    cfg.max_starts_per_tick = 1;
    expect_status("B init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
    coldchain_room_input_t in[1];
    coldchain_output_t out;

    in[0] = input_normal(15);
    expect_status("B flat", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT, in,
                                           &out),
                  COLDCHAIN_OK);
    expect_i32("B flat eff 20", out.eff_setpoint_dc, 20);
    expect_i32("B flat in band no start", (int32_t)out.run_mask, 0);

    expect_status("B valley", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_VALLEY,
                                             in, &out),
                  COLDCHAIN_OK);
    expect_i32("B valley eff 0", out.eff_setpoint_dc, 0);
    expect_i32("B valley 15>10 starts", (int32_t)out.run_mask, 1);

    /* Stop the room under FLAT at temp=5 (<10) once min_on=60 is met. */
    in[0] = input_normal(5);
    expect_status("B flat stop", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                                in, &out),
                  COLDCHAIN_OK);
    expect_i32("B flat stop mask 0", (int32_t)out.run_mask, 0);

    /* Wait out min_off=60 while demand is clear (temp=5 < 10). */
    expect_status("B wait min_off", coldchain_tick(&st, 60,
                                                   COLDCHAIN_TARIFF_FLAT, in,
                                                   &out),
                  COLDCHAIN_OK);
    expect_i32("B wait mask 0", (int32_t)out.run_mask, 0);

    /* PEAK eff=40, band 30..50: temp=45 is inside band -> no new start. */
    in[0] = input_normal(45);
    expect_status("B peak in band", coldchain_tick(&st, 60,
                                                   COLDCHAIN_TARIFF_PEAK, in,
                                                   &out),
                  COLDCHAIN_OK);
    expect_i32("B peak eff 40", out.eff_setpoint_dc, 40);
    expect_i32("B peak 45 in band no start", (int32_t)out.run_mask, 0);

    /* temp=55 > 50 -> start under PEAK eff=40. */
    in[0] = input_normal(55);
    expect_status("B peak 55", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                              in, &out),
                  COLDCHAIN_OK);
    expect_i32("B peak eff 40 2", out.eff_setpoint_dc, 40);
    expect_i32("B peak 55>50 starts", (int32_t)out.run_mask, 1);
    printf("PASS scenarioB eff=20/0/40 masks=0/1/1\n");
}

/* ---------------- Scenario C: defrost scheduling ------------------- */
static void test_c_defrost(void) {
    coldchain_config_t cfg = default_config();
    cfg.room_count = 2;
    cfg.max_running = 2;
    cfg.defrost_interval_s = 120;
    cfg.defrost_duration_s = 60;
    cfg.defrost_max_defer_s = 120;
    coldchain_room_input_t in[2] = {input_normal(20), input_normal(20)};
    coldchain_output_t out;

    /* PEAK: defer until interval+max_defer=240, force one room. */
    {
        coldchain_t st;
        expect_status("C peak init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        expect_status("C peak t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C peak t1 el=60 no defrost", (int32_t)out.defrost_mask, 0);
        expect_status("C peak t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C peak t2 el=120 deferred", (int32_t)out.defrost_mask, 0);
        expect_status("C peak t3", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C peak t3 el=180 deferred", (int32_t)out.defrost_mask, 0);
        expect_status("C peak t4", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C peak t4 el=240 forced idx0", (int32_t)out.defrost_mask,
                   0x1);
        expect_status("C peak t5", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C peak t5 idx0 done, no same-tick stacked force",
                   (int32_t)out.defrost_mask, 0);
        expect_status("C peak t6", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_PEAK,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C peak t6 idx1 forced", (int32_t)out.defrost_mask, 0x2);
    }

    /* FLAT: due at t2 starts idx0; idx1 waits (timer keeps accumulating)
     * and starts at t3 when idx0 ends. */
    {
        coldchain_t st;
        expect_status("C flat init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        expect_status("C flat t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C flat t1 no defrost", (int32_t)out.defrost_mask, 0);
        expect_status("C flat t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C flat t2 idx0 due", (int32_t)out.defrost_mask, 0x1);
        expect_status("C flat t3", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C flat t3 idx0 done, idx1 starts", (int32_t)out.defrost_mask,
                   0x2);
        expect_status("C flat t4", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                                  in, &out),
                      COLDCHAIN_OK);
        expect_i32("C flat t4 idx1 done", (int32_t)out.defrost_mask, 0);
    }
    printf("PASS scenarioC peak=defer@120/180 force@240 one-room(t5=0,t6=idx1) "
           "flat=idx0@t2 idx1@t3\n");
}

/* ---------------- Scenario D1: sensor bad -------------------------- */
static void test_d1_sensor_bad(void) {
    {
        coldchain_t st;
        coldchain_config_t cfg = default_config();
        cfg.room_count = 2;
        cfg.max_running = 2;
        cfg.max_starts_per_tick = 1;
        expect_status("D1 init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[2] = {input_normal(90), input_normal(40)};
        coldchain_output_t out;
        expect_status("D1 t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                              in, &out),
                      COLDCHAIN_OK);
        expect_i32("D1 t1 idx0 starts", (int32_t)out.run_mask, 0x1);
        expect_i64("D1 t1 excursion 60", out.excursion_total_s, 60);

        in[0].valid = false; /* running room sensor fails */
        expect_status("D1 t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                              in, &out),
                      COLDCHAIN_OK);
        expect_i32("D1 t2 run idx0 off idx1 backfill",
                   (int32_t)out.run_mask, 0x2);
        expect_i32("D1 t2 starts 1", out.starts_this_tick, 1);
        expect_i32("D1 t2 sensor_bad 0b01", (int32_t)out.sensor_bad_mask, 0x1);
        expect_i32("D1 t2 degraded 0b01", (int32_t)out.degraded_mask, 0x1);
        expect_i32("D1 t2 fault 0", (int32_t)out.fault_mask, 0);
        expect_i32("D1 t2 alarm 0", (int32_t)out.alarm_high_mask, 0);
        expect_i64("D1 t2 excursion not incremented on bad",
                   out.excursion_total_s, 60);
        coldchain_room_record_t rec;
        expect_status("D1 rec0", coldchain_get_room_record(&st, 0, &rec),
                      COLDCHAIN_OK);
        expect_i64("D1 rec0 excursion stays 60", rec.excursion_s, 60);
        expect_i64("D1 rec0 sensor_bad_s 60", rec.sensor_bad_s, 60);
        expect_i32("D1 rec0 max_temp 90", rec.max_temp_dc, 90);
        expect_true("D1 rec0 has temp", rec.has_max_temp);
        expect_i64("D1 rec0 episodes 0", rec.alarm_episodes, 0);
    }
    {
        /* Out-of-range temp with valid=true is treated as sensor bad. */
        coldchain_t st;
        coldchain_config_t cfg = default_config();
        cfg.room_count = 1;
        cfg.max_running = 1;
        cfg.max_starts_per_tick = 1;
        expect_status("D1b init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[1] = {input_normal(40)};
        coldchain_output_t out;
        expect_status("D1b t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                               in, &out),
                      COLDCHAIN_OK);
        expect_i32("D1b t1 starts", (int32_t)out.run_mask, 0x1);
        in[0] = input_normal(999);
        expect_status("D1b t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                               in, &out),
                      COLDCHAIN_OK);
        expect_i32("D1b t2 run mask 0", (int32_t)out.run_mask, 0);
        expect_i32("D1b t2 sensor_bad", (int32_t)out.sensor_bad_mask, 0x1);
        expect_i32("D1b t2 degraded", (int32_t)out.degraded_mask, 0x1);
        expect_i32("D1b t2 alarm masked", (int32_t)out.alarm_high_mask, 0);
        expect_i64("D1b t2 excursion 0", out.excursion_total_s, 0);
        coldchain_room_record_t rec;
        expect_status("D1b rec", coldchain_get_room_record(&st, 0, &rec),
                      COLDCHAIN_OK);
        expect_i32("D1b max_temp stays 40", rec.max_temp_dc, 40);
        expect_i64("D1b sensor_bad_s 60", rec.sensor_bad_s, 60);
    }
    printf("PASS scenarioD1 sensor_bad: commanded off, degraded set, "
           "excursion frozen, backfill ok, temp=999 bad\n");
}

/* ---------------- Scenario D2: door grace alarm -------------------- */
static void test_d2_door_alarm(void) {
    coldchain_config_t cfg = default_config();
    cfg.room_count = 1;
    cfg.max_running = 1;
    cfg.max_starts_per_tick = 1;
    coldchain_output_t out;
    coldchain_room_record_t rec;

    /* Door closed: threshold 300; tick6 continuous=360>300 first alarm. */
    {
        coldchain_t st;
        expect_status("D2 closed init", coldchain_init(&st, &cfg),
                      COLDCHAIN_OK);
        coldchain_room_input_t in[1] = {input_normal(90)};
        for (int k = 1; k <= 5; k++) {
            expect_status("D2 closed tick", coldchain_tick(
                              &st, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                          COLDCHAIN_OK);
            expect_i32("D2 closed pre-alarm", (int32_t)out.alarm_high_mask, 0);
            expect_i64("D2 closed excursion per tick", out.excursion_total_s,
                       60LL * k);
        }
        expect_status("D2 closed t6", coldchain_tick(
                          &st, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("D2 closed t6 alarm", (int32_t)out.alarm_high_mask, 0x1);
        expect_i64("D2 closed t6 excursion 360", out.excursion_total_s, 360);
        expect_status("D2 closed rec", coldchain_get_room_record(&st, 0, &rec),
                      COLDCHAIN_OK);
        expect_i64("D2 closed episodes 1", rec.alarm_episodes, 1);
        expect_i64("D2 closed rec excursion 360", rec.excursion_s, 360);

        /* Back below alarm clears continuous + alarm; episodes stay 1. */
        in[0] = input_normal(70);
        expect_status("D2 closed clear", coldchain_tick(
                          &st, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("D2 closed cleared", (int32_t)out.alarm_high_mask, 0);
        /* One more hot tick starts continuous at 60 again -> no alarm. */
        in[0] = input_normal(90);
        expect_status("D2 closed re-rise", coldchain_tick(
                          &st, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("D2 closed re-rise no alarm", (int32_t)out.alarm_high_mask,
                   0);
        expect_status("D2 closed rec2", coldchain_get_room_record(&st, 0, &rec),
                      COLDCHAIN_OK);
        expect_i64("D2 closed episodes still 1", rec.alarm_episodes, 1);
    }

    /* Door open: threshold 300+600=900; tick16 960>900 first alarm. */
    {
        coldchain_t st;
        expect_status("D2 open init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[1] = {input_normal(90)};
        in[0].door_open = true;
        for (int k = 1; k <= 15; k++) {
            expect_status("D2 open tick", coldchain_tick(
                              &st, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                          COLDCHAIN_OK);
            expect_i32("D2 open pre-alarm", (int32_t)out.alarm_high_mask, 0);
            expect_i64("D2 open excursion per tick", out.excursion_total_s,
                       60LL * k);
        }
        expect_status("D2 open t16", coldchain_tick(
                          &st, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("D2 open t16 alarm", (int32_t)out.alarm_high_mask, 0x1);
        expect_i64("D2 open t16 excursion 960", out.excursion_total_s, 960);
        expect_status("D2 open rec", coldchain_get_room_record(&st, 0, &rec),
                      COLDCHAIN_OK);
        expect_i64("D2 open episodes 1", rec.alarm_episodes, 1);
        expect_i64("D2 open rec excursion 960", rec.excursion_s, 960);
    }
    printf("PASS scenarioD2 alarm closed@tick6(360>300) "
           "open@tick16(960>900) excursion=360/960 episodes=1\n");
}

/* ---------------- Scenario D3: compressor fault -------------------- */
static void test_d3_fault(void) {
    {
        coldchain_t st;
        coldchain_config_t cfg = default_config();
        cfg.room_count = 2;
        cfg.max_running = 1;
        cfg.max_starts_per_tick = 1;
        expect_status("D3 init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[2] = {input_normal(50), input_normal(50)};
        coldchain_output_t out;
        expect_status("D3 t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                              in, &out),
                      COLDCHAIN_OK);
        expect_i32("D3 t1 idx0 starts", (int32_t)out.run_mask, 0x1);
        in[0].compressor_fault = true;
        expect_status("D3 t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                              in, &out),
                      COLDCHAIN_OK);
        expect_i32("D3 t2 idx1 backfills", (int32_t)out.run_mask, 0x2);
        expect_i32("D3 t2 fault 0b01", (int32_t)out.fault_mask, 0x1);
        expect_i32("D3 t2 degraded 0b01", (int32_t)out.degraded_mask, 0x1);
        expect_i32("D3 t2 starts 1", out.starts_this_tick, 1);
    }
    {
        /* max_starts_per_tick=1 limits backfill to one room per tick. */
        coldchain_t st;
        coldchain_config_t cfg = default_config();
        cfg.room_count = 3;
        cfg.max_running = 3;
        cfg.max_starts_per_tick = 1;
        expect_status("D3b init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[3] = {input_normal(50), input_normal(50),
                                        input_normal(50)};
        coldchain_output_t out;
        expect_status("D3b t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                               in, &out),
                      COLDCHAIN_OK);
        expect_i32("D3b t1 idx0 starts", (int32_t)out.run_mask, 0x1);
        in[0].compressor_fault = true;
        expect_status("D3b t2", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                               in, &out),
                      COLDCHAIN_OK);
        expect_i32("D3b t2 only idx1 starts (max_starts=1)",
                   (int32_t)out.run_mask, 0x2);
        expect_i32("D3b t2 fault 0b01", (int32_t)out.fault_mask, 0x1);
        expect_i32("D3b t2 starts 1", out.starts_this_tick, 1);
    }
    {
        /* All rooms faulted -> no compressor runs. */
        coldchain_t st;
        coldchain_config_t cfg = default_config();
        cfg.room_count = 2;
        cfg.max_running = 2;
        cfg.max_starts_per_tick = 1;
        expect_status("D3c init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[2] = {input_normal(50), input_normal(50)};
        in[0].compressor_fault = true;
        in[1].compressor_fault = true;
        coldchain_output_t out;
        expect_status("D3c t1", coldchain_tick(&st, 60, COLDCHAIN_TARIFF_FLAT,
                                               in, &out),
                      COLDCHAIN_OK);
        expect_i32("D3c all fault run 0", (int32_t)out.run_mask, 0);
        expect_i32("D3c all fault mask 0b11", (int32_t)out.fault_mask, 0x3);
        expect_i32("D3c all degraded 0b11", (int32_t)out.degraded_mask, 0x3);
        expect_i32("D3c running_count 0", out.running_count, 0);
    }
    printf("PASS scenarioD3 fault degraded+forced off, next-tick backfill "
           "capped by max_starts, all-fault run_mask=0\n");
}

/* ---------------- Scenario D4: config + bad tick args -------------- */
static void test_d4_config_and_tick_errors(void) {
    coldchain_t st;
    coldchain_config_t cfg;

    cfg = default_config();
    cfg.band_dc = 0;
    expect_status("D4 band=0", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.max_running = 0;
    expect_status("D4 max_running=0", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.setpoint_dc = 70;
    cfg.peak_raise_dc = 20;
    cfg.alarm_high_dc = 80; /* 70 + 20 = 90 > 80 */
    expect_status("D4 peak raise over alarm", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.room_count = COLDCHAIN_MAX_ROOMS + 1;
    expect_status("D4 room_count=9", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.defrost_duration_s = cfg.defrost_interval_s;
    expect_status("D4 defrost_duration>=interval", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.defrost_duration_s = 0;
    expect_status("D4 defrost_duration=0", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.defrost_interval_s = 0;
    expect_status("D4 defrost_interval=0", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.max_starts_per_tick = 0;
    expect_status("D4 max_starts=0", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.floor_dc = 25; /* floor > setpoint */
    expect_status("D4 floor>setpoint", coldchain_init(&st, &cfg),
                  COLDCHAIN_ERR_CONFIG);

    cfg = default_config();
    cfg.room_count = COLDCHAIN_MAX_ROOMS;
    cfg.max_running = COLDCHAIN_MAX_ROOMS;
    cfg.max_starts_per_tick = COLDCHAIN_MAX_ROOMS;
    expect_status("D4 boundary 8 rooms accepted", coldchain_init(&st, &cfg),
                  COLDCHAIN_OK);

    /* dt=0 and illegal tariff return errors without mutating state. */
    coldchain_config_t okcfg = default_config();
    okcfg.room_count = 2;
    okcfg.max_running = 1;
    okcfg.max_starts_per_tick = 1;
    coldchain_t st_err;
    coldchain_t st_ok;
    expect_status("D4 err init", coldchain_init(&st_err, &okcfg), COLDCHAIN_OK);
    expect_status("D4 ok init", coldchain_init(&st_ok, &okcfg), COLDCHAIN_OK);
    coldchain_room_input_t in[2] = {input_normal(50), input_normal(50)};
    coldchain_output_t out;
    coldchain_output_t out_ok;
    expect_status("D4 err baseline", coldchain_tick(
                      &st_err, 60, COLDCHAIN_TARIFF_FLAT, in, &out),
                  COLDCHAIN_OK);
    expect_status("D4 ok baseline", coldchain_tick(
                      &st_ok, 60, COLDCHAIN_TARIFF_FLAT, in, &out_ok),
                  COLDCHAIN_OK);
    expect_i32("D4 baseline mask 0b01", (int32_t)out.run_mask, 0x1);

    coldchain_t snapshot = st_err;
    expect_status("D4 dt=0", coldchain_tick(&st_err, 0, COLDCHAIN_TARIFF_FLAT,
                                           in, &out),
                  COLDCHAIN_ERR_DT);
    expect_i32("D4 dt=0 no commands", (int32_t)out.run_mask, 0);
    expect_true("D4 dt=0 state unchanged",
                memcmp(&snapshot, &st_err, sizeof(st_err)) == 0);

    expect_status("D4 bad tariff", coldchain_tick(
                      &st_err, 60, (coldchain_tariff_t)99, in, &out),
                  COLDCHAIN_ERR_TARIFF);
    expect_i32("D4 bad tariff no commands", (int32_t)out.run_mask, 0);
    expect_true("D4 bad tariff state unchanged",
                memcmp(&snapshot, &st_err, sizeof(st_err)) == 0);

    coldchain_output_t out_err;
    expect_status("D4 err recover", coldchain_tick(
                      &st_err, 60, COLDCHAIN_TARIFF_FLAT, in, &out_err),
                  COLDCHAIN_OK);
    expect_status("D4 ok control", coldchain_tick(
                      &st_ok, 60, COLDCHAIN_TARIFF_FLAT, in, &out_ok),
                  COLDCHAIN_OK);
    expect_true("D4 post-error output equals control",
                memcmp(&out_err, &out_ok, sizeof(out_err)) == 0);
    expect_true("D4 post-error state equals control",
                memcmp(&st_err, &st_ok, sizeof(st_err)) == 0);
    expect_i32("D4 recover mask 0b01", (int32_t)out_err.run_mask, 0x1);
    expect_i32("D4 recover starts 0", out_err.starts_this_tick, 0);
    printf("PASS scenarioD4 config_rejected=9 dt/tariff errors state-unchanged "
           "recovery==control\n");
}

/* ---------------- Scenario E: anti-short-cycle --------------------- */
static void test_e_short_cycle(void) {
    coldchain_config_t cfg = default_config();
    cfg.room_count = 1;
    cfg.max_running = 1;
    cfg.max_starts_per_tick = 1;
    coldchain_output_t out;

    {
        coldchain_t st;
        expect_status("E init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[1] = {input_normal(50)};
        expect_status("E t1 start", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E t1 mask 1", (int32_t)out.run_mask, 1);
        expect_status("E t2 run 30s", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E t2 mask 1", (int32_t)out.run_mask, 1);
        in[0] = input_normal(5); /* clears demand; run_s reaches 60=min_on */
        expect_status("E t3 stop", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E t3 stopped", (int32_t)out.run_mask, 0);
        in[0] = input_normal(50); /* demand returns while off_s=30 */
        expect_status("E t4 within min_off", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E t4 off_s=30<60 no start", (int32_t)out.run_mask, 0);
        expect_i32("E t4 starts 0", out.starts_this_tick, 0);
        expect_status("E t5 min_off met", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E t5 off_s=60 start", (int32_t)out.run_mask, 1);
        expect_i32("E t5 starts 1", out.starts_this_tick, 1);
    }
    {
        /* min_on also holds: demand clear at 30s cannot stop early. */
        coldchain_t st;
        expect_status("E2 init", coldchain_init(&st, &cfg), COLDCHAIN_OK);
        coldchain_room_input_t in[1] = {input_normal(50)};
        expect_status("E2 t1 start", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E2 t1 mask 1", (int32_t)out.run_mask, 1);
        in[0] = input_normal(5);
        expect_status("E2 t2 clear demand early", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E2 t2 still running (run_s=30<min_on)", (int32_t)out.run_mask,
                   1);
        expect_status("E2 t3 min_on met", coldchain_tick(
                          &st, 30, COLDCHAIN_TARIFF_FLAT, in, &out),
                      COLDCHAIN_OK);
        expect_i32("E2 t3 stops", (int32_t)out.run_mask, 0);
    }
    printf("PASS scenarioE min_off=30<60 hold ->60 start, "
           "min_on blocks early stop\n");
}

int main(void) {
    test_a_rotation();
    test_b_tariff();
    test_c_defrost();
    test_d1_sensor_bad();
    test_d2_door_alarm();
    test_d3_fault();
    test_d4_config_and_tick_errors();
    test_e_short_cycle();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("coldchain-pack smoke PASS\n");
        return 0;
    }
    printf("coldchain-pack smoke FAIL\n");
    return 1;
}
