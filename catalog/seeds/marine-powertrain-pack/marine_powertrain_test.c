/* marine-powertrain-pack hand-checked host test. Expected values below are
 * derived by hand from the pack spec (default config: rpm warn 1800 /
 * crit 2400 / hyst 100, torque warn 85 / crit 95 / hyst 5, coolant warn
 * 90 / crit 100 / hyst 3, oil LOW-direction crit 200 / warn 350 / hyst 30;
 * bounds rpm 0..10000, torque 0..100, coolant -40..150, oil 0..1000;
 * max_age 60 s, max_dt 3600 s, ring capacity 128), never from the
 * implementation output.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror marine_powertrain.c \
 *       marine_powertrain_test.c -lm
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "marine_powertrain.h"

static int failures;

typedef struct {
    int alarm;
    int rpm_state;
    int torque_state;
    int coolant_state;
    int oil_state;
    int worst_param;
    unsigned backlog;
    unsigned dropped;
    unsigned event_count;
    bool valid;
    marine_pt_reason_t reason;
} want_t;

static bool near(double a, double b) {
    return fabs(a - b) <= 1e-9;
}

static void check_decision(const char *name, marine_pt_decision_t d,
                           const want_t *w) {
    int bad = 0;
    if ((int)d.alarm_level != w->alarm) bad = 1;
    if ((int)d.rpm_state != w->rpm_state) bad = 1;
    if ((int)d.torque_state != w->torque_state) bad = 1;
    if ((int)d.coolant_state != w->coolant_state) bad = 1;
    if ((int)d.oil_state != w->oil_state) bad = 1;
    if ((int)d.worst_param != w->worst_param) bad = 1;
    if (d.backlog != w->backlog) bad = 1;
    if (d.dropped != w->dropped) bad = 1;
    if (d.event_count != w->event_count) bad = 1;
    if (d.valid != w->valid) bad = 1;
    if (d.reason != w->reason) bad = 1;
    if (!bad) return;
    fprintf(stderr,
            "FAIL %s: got alarm=%s rpm_s=%s torque_s=%s coolant_s=%s "
            "oil_s=%s worst=%s backlog=%u dropped=%u events=%u valid=%d "
            "reason=%s; want alarm=%d states={%d,%d,%d,%d} worst=%d "
            "backlog=%u dropped=%u events=%u valid=%d reason=%s\n",
            name, marine_pt_alarm_name(d.alarm_level),
            marine_pt_param_state_name(d.rpm_state),
            marine_pt_param_state_name(d.torque_state),
            marine_pt_param_state_name(d.coolant_state),
            marine_pt_param_state_name(d.oil_state),
            marine_pt_param_name(d.worst_param), d.backlog, d.dropped,
            d.event_count, d.valid ? 1 : 0,
            marine_pt_reason_name(d.reason), w->alarm, w->rpm_state,
            w->torque_state, w->coolant_state, w->oil_state, w->worst_param,
            w->backlog, w->dropped, w->event_count, w->valid ? 1 : 0,
            marine_pt_reason_name(w->reason));
    failures++;
}

static void expect_int(const char *name, const char *what, long got,
                       long want) {
    if (got == want) return;
    fprintf(stderr, "FAIL %s: %s got %ld want %ld\n", name, what, got, want);
    failures++;
}

static void expect_u32(const char *name, const char *what, uint32_t got,
                       uint32_t want) {
    if (got == want) return;
    fprintf(stderr, "FAIL %s: %s got %u want %u\n", name, what, got, want);
    failures++;
}

static void expect_double(const char *name, const char *what, double got,
                          double want) {
    if (near(got, want)) return;
    fprintf(stderr, "FAIL %s: %s got %.6f want %.6f\n", name, what, got,
            want);
    failures++;
}

static void expect_bool(const char *name, const char *what, bool got,
                        bool want) {
    if (got == want) return;
    fprintf(stderr, "FAIL %s: %s got %d want %d\n", name, what, got ? 1 : 0,
            want ? 1 : 0);
    failures++;
}

static marine_pt_input_t base_input(void) {
    marine_pt_input_t in;
    memset(&in, 0, sizeof(in));
    in.engine_rpm = 1500.0;
    in.torque_pct = 60.0;
    in.coolant_temp_c = 80.0;
    in.oil_press_kpa = 450.0;
    in.link_up = 1.0;
    in.dt_s = 1.0;
    in.data_age_s = 0.0;
    in.quality_good = true;
    return in;
}

static void test_defaults_and_names(void) {
    if (!marine_pt_config_valid(&marine_pt_default_config)) {
        fprintf(stderr, "FAIL default config must be valid\n");
        failures++;
    }
    if (marine_pt_config_valid(NULL)) {
        fprintf(stderr, "FAIL NULL config must be invalid\n");
        failures++;
    }
    marine_pt_state_t st;
    marine_pt_state_init(&st);
    if (!marine_pt_state_valid(&marine_pt_default_config, &st)) {
        fprintf(stderr, "FAIL init state must be valid\n");
        failures++;
    }
    if (marine_pt_state_valid(&marine_pt_default_config, NULL) ||
        marine_pt_state_valid(NULL, &st)) {
        fprintf(stderr, "FAIL NULL state/cfg must be invalid\n");
        failures++;
    }
    if (strcmp(marine_pt_alarm_name(MARINE_PT_ALARM_DATA_INVALID),
               "data_invalid") != 0 ||
        strcmp(marine_pt_param_state_name(MARINE_PT_STATE_CRITICAL),
               "critical") != 0 ||
        strcmp(marine_pt_param_name(MARINE_PT_PARAM_OIL), "oil") != 0 ||
        strcmp(marine_pt_event_type_name(MARINE_PT_EVENT_LINK_UP),
               "link_up") != 0 ||
        strcmp(marine_pt_reason_name(MARINE_PT_REASON_STALE), "stale") != 0) {
        fprintf(stderr, "FAIL symbolic names mismatch\n");
        failures++;
    }
}

/* t1 normal: rpm 1500 < 1800, torque 60 < 85, coolant 80 < 90,
 * oil 450 > 350 -> all OK; alarm OK; worst none; valid.
 * t2 warn: rpm 1900 >= 1800, torque 90 >= 85, coolant 92 >= 90, oil 400
 * OK -> states {1,1,1,0}; worst tie between rpm/torque/coolant -> rpm
 * (precedence rpm > torque > coolant > oil); ALARM_CHANGE event (0->1).
 * t3 critical: rpm 2500 >= 2400, torque 96 >= 95, coolant 105 >= 100,
 * oil 150 <= 200 -> all 2; alarm critical; worst rpm; ALARM_CHANGE.
 * t4 hysteresis hold at critical: rpm 2350 >= crit-hyst 2300; torque 91
 * >= 90; coolant 98 >= 97; oil 220 <= 230 -> all stay critical, no event.
 * t5 drop below crit release but above warn: rpm 2299 (<2300, >=1800) ->
 * warn; torque 89 (<90, >=85) -> warn; coolant 96 (<97, >=90) -> warn;
 * oil 231 (>230, <=350) -> warn; alarm warn; ALARM_CHANGE.
 * t6 warn hysteresis hold: rpm 1750 >= warn-hyst 1700; torque 82 >= 80;
 * coolant 88 >= 87; oil 360 <= 380 -> all stay warn, no event.
 * t7 below warn release: rpm 1699 < 1700; torque 79 < 80; coolant 86 < 87;
 * oil 381 > 380 -> all OK; ALARM_CHANGE warn->ok.
 * now_s after 7 ticks of dt=1 is 7. No link-down so ring stays empty. */
static void test_alarm_sequence_and_hysteresis(void) {
    const marine_pt_config_t *cfg = &marine_pt_default_config;
    marine_pt_state_t st;
    marine_pt_input_t in;
    marine_pt_decision_t d;
    marine_pt_state_t snapshot;

    marine_pt_state_init(&st);

    in = base_input();
    snapshot = st;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w1 = {0, 0, 0, 0, 0, 0, 0, 0, 0, true, MARINE_PT_REASON_OK};
    check_decision("t1-normal", d, &w1);
    if (memcmp(&st, &snapshot, sizeof(st)) != 0) {
        fprintf(stderr, "FAIL evaluate mutated const state\n");
        failures++;
    }
    expect_double("t1", "next.now_s", d.next_state.now_s, 1.0);
    st = d.next_state;

    in = base_input();
    in.engine_rpm = 1900.0;
    in.torque_pct = 90.0;
    in.coolant_temp_c = 92.0;
    in.oil_press_kpa = 400.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w2 = {1, 1, 1, 1, 0, 1, 0, 0, 1, true, MARINE_PT_REASON_OK};
    check_decision("t2-warn", d, &w2);
    st = d.next_state;
    /* event slot 0: seq1 alarm_change alarm=warn param=rpm value=1900 @ts2 */
    marine_pt_event_t ev;
    if (!marine_pt_event_read(&st, 0, &ev)) {
        fprintf(stderr, "FAIL t2 event slot 0 unreadable\n");
        failures++;
    } else {
        expect_u32("t2 event", "seq", ev.seq, 1);
        expect_int("t2 event", "type", ev.type, MARINE_PT_EVENT_ALARM_CHANGE);
        expect_int("t2 event", "alarm", ev.alarm, 1);
        expect_int("t2 event", "param", ev.param, MARINE_PT_PARAM_RPM);
        expect_double("t2 event", "value", ev.value, 1900.0);
        expect_double("t2 event", "ts", ev.ts_s, 2.0);
    }

    in = base_input();
    in.engine_rpm = 2500.0;
    in.torque_pct = 96.0;
    in.coolant_temp_c = 105.0;
    in.oil_press_kpa = 150.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w3 = {2, 2, 2, 2, 2, 1, 0, 0, 2, true, MARINE_PT_REASON_OK};
    check_decision("t3-critical", d, &w3);
    st = d.next_state;

    in = base_input();
    in.engine_rpm = 2350.0;
    in.torque_pct = 91.0;
    in.coolant_temp_c = 98.0;
    in.oil_press_kpa = 220.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w4 = {2, 2, 2, 2, 2, 1, 0, 0, 2, true, MARINE_PT_REASON_OK};
    check_decision("t4-critical-hyst-hold", d, &w4);
    st = d.next_state;

    in = base_input();
    in.engine_rpm = 2299.0;
    in.torque_pct = 89.0;
    in.coolant_temp_c = 96.0;
    in.oil_press_kpa = 231.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w5 = {1, 1, 1, 1, 1, 1, 0, 0, 3, true, MARINE_PT_REASON_OK};
    check_decision("t5-drop-to-warn", d, &w5);
    st = d.next_state;

    in = base_input();
    in.engine_rpm = 1750.0;
    in.torque_pct = 82.0;
    in.coolant_temp_c = 88.0;
    in.oil_press_kpa = 360.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w6 = {1, 1, 1, 1, 1, 1, 0, 0, 3, true, MARINE_PT_REASON_OK};
    check_decision("t6-warn-hyst-hold", d, &w6);
    st = d.next_state;

    in = base_input();
    in.engine_rpm = 1699.0;
    in.torque_pct = 79.0;
    in.coolant_temp_c = 86.0;
    in.oil_press_kpa = 381.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w7 = {0, 0, 0, 0, 0, 0, 0, 0, 4, true, MARINE_PT_REASON_OK};
    check_decision("t7-clear-ok", d, &w7);
    st = d.next_state;
    expect_double("t7", "now_s", st.now_s, 7.0);
    expect_u32("t7", "ring_count", st.ring_count, 0);
    expect_int("t7", "last_alarm", (int)st.last_alarm, 0);

    /* Purity: same (cfg,state,input) gives identical decision. */
    marine_pt_decision_t d_a = marine_pt_evaluate(cfg, &st, &in);
    marine_pt_decision_t d_b = marine_pt_evaluate(cfg, &st, &in);
    if (memcmp(&d_a, &d_b, sizeof(d_a)) != 0) {
        fprintf(stderr, "FAIL evaluate is not deterministic\n");
        failures++;
    }
}

/* Start with a warn latch, then fail closed with bad quality, stale and a
 * recover tick whose values sit inside the warn hysteresis band to prove
 * the latched warn state was preserved (not reset by bad data).
 * warn tick (rpm 1900, torque 90, coolant 92, oil 400): states {1,1,1,0},
 * alarm warn, worst rpm, event_count 1 (OK->WARN), now_s 1.
 * bad-quality tick (values normal, link up, dt 5): outputs preserve states
 * {1,1,1,0}, worst rpm; alarm data_invalid; valid false; reason quality;
 * now_s stays 1; event_count 2 (DATA_INVALID edge); ts of event = 1.
 * stale tick (age 61, link 0): still invalid; already last_invalid so no
 * new event (event_count 2); link down is NOT processed on invalid tick so
 * ring stays empty and backlog 0; reason stale.
 * recovery tick: rpm 1750 (>=1700 warn-hyst), torque 82 (>=80), coolant 88
 * (>=87), oil 360 (<=380) -> all stay warn; alarm warn; no alarm change
 * (last_alarm was warn) so event_count stays 2; valid; now_s = 2.
 * another bad-quality tick after recovery: new DATA_INVALID edge ->
 * event_count 3. */
static void test_fail_closed_preserves_state(void) {
    const marine_pt_config_t *cfg = &marine_pt_default_config;
    marine_pt_state_t st;
    marine_pt_input_t in;
    marine_pt_decision_t d;

    marine_pt_state_init(&st);
    in = base_input();
    in.engine_rpm = 1900.0;
    in.torque_pct = 90.0;
    in.coolant_temp_c = 92.0;
    in.oil_press_kpa = 400.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t w0 = {1, 1, 1, 1, 0, 1, 0, 0, 1, true, MARINE_PT_REASON_OK};
    check_decision("warn-latch", d, &w0);
    st = d.next_state;

    in = base_input();
    in.dt_s = 5.0;
    in.quality_good = false;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t wq = {3, 1, 1, 1, 0, 1, 0, 0, 2, false,
                 MARINE_PT_REASON_QUALITY};
    check_decision("quality-fail-closed", d, &wq);
    expect_double("quality", "now_s", d.next_state.now_s, 1.0);
    st = d.next_state;
    marine_pt_event_t ev;
    if (!marine_pt_event_read(&st, 1, &ev)) {
        fprintf(stderr, "FAIL DATA_INVALID event unreadable\n");
        failures++;
    } else {
        expect_u32("quality event", "seq", ev.seq, 2);
        expect_int("quality event", "type", ev.type,
                   MARINE_PT_EVENT_DATA_INVALID);
        expect_int("quality event", "alarm", ev.alarm, 3);
        expect_double("quality event", "ts", ev.ts_s, 1.0);
        expect_double("quality event", "value", ev.value, 0.0);
    }

    in = base_input();
    in.data_age_s = 61.0;
    in.link_up = 0.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t ws = {3, 1, 1, 1, 0, 1, 0, 0, 2, false, MARINE_PT_REASON_STALE};
    check_decision("stale-fail-closed", d, &ws);
    expect_double("stale", "now_s", d.next_state.now_s, 1.0);
    expect_u32("stale", "backlog", d.next_state.ring_count, 0);
    st = d.next_state;

    in = base_input();
    in.engine_rpm = 1750.0;
    in.torque_pct = 82.0;
    in.coolant_temp_c = 88.0;
    in.oil_press_kpa = 360.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t wr = {1, 1, 1, 1, 0, 1, 0, 0, 2, true, MARINE_PT_REASON_OK};
    check_decision("recover-preserved-hysteresis", d, &wr);
    expect_double("recover", "now_s", d.next_state.now_s, 2.0);
    st = d.next_state;
    expect_bool("recover", "last_invalid", st.last_invalid, false);

    in = base_input();
    in.quality_good = false;
    d = marine_pt_evaluate(cfg, &st, &in);
    want_t wq2 = {3, 1, 1, 1, 0, 1, 0, 0, 3, false,
                  MARINE_PT_REASON_QUALITY};
    check_decision("second-quality-edge", d, &wq2);
}

/* Ring capacity 4 (custom config, rest default). All ticks dt=1, link up 1
 * unless stated. now_s advances by 1 on each valid tick.
 * t1 link1 normal rpm1500: now 1, events 0, ring 0.
 * t2 link0 rpm1600: ring write seq1 ts2 alarm0 worst none; LINK_DOWN event
 *    seq1 value=backlog 1; backlog1 dropped0 events1.
 * t3 link0 rpm1900: warn (rpm only); ring seq2 ts3 alarm1 worst rpm;
 *    ALARM_CHANGE seq2 value1900 ts3; backlog2 events2.
 * t4 link0 rpm2500: critical; ring seq3 ts4 alarm2 worst rpm;
 *    ALARM_CHANGE seq3 value2500 ts4; backlog3 events3.
 * t5 link0 rpm1900: warn; ring seq4 ts5 alarm1; ALARM_CHANGE seq4
 *    value1900 ts5; backlog4 events4.
 * t6 link0 rpm1900: warn; ring full -> overwrite seq1, seq becomes 5,
 *    dropped1, ring holds seq2..5; no event; events4.
 * t7 link0 rpm1900: overwrite seq2 -> seq6, dropped2, ring holds seq3..6.
 * t8 link1 rpm1900: no ring write; LINK_UP seq5 value=backlog 4 ts8;
 *    alarm unchanged (warn) no alarm event; events5; backlog4 dropped2.
 * drain order: seq 3(ts4,rpm2500,alarm2), 4(ts5,rpm1900,alarm1),
 *    5(ts6,rpm1900,alarm1), 6(ts7,rpm1900,alarm1) -> contiguous 3..6;
 *    5th drain returns false.
 * t9 link1 rpm1900 dt1: now 9, backlog 0 dropped2 events5 valid warn. */
static void test_weak_link_ring_and_drain(void) {
    marine_pt_config_t cfg = marine_pt_default_config;
    cfg.ring_capacity = 4u;
    if (!marine_pt_config_valid(&cfg)) {
        fprintf(stderr, "FAIL ring_capacity=4 config must be valid\n");
        failures++;
    }
    marine_pt_state_t st;
    marine_pt_input_t in;
    marine_pt_decision_t d;
    marine_pt_state_init(&st);

    in = base_input();
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w1 = {0, 0, 0, 0, 0, 0, 0, 0, 0, true, MARINE_PT_REASON_OK};
    check_decision("ring-t1", d, &w1);
    st = d.next_state;

    in = base_input();
    in.link_up = 0.0;
    in.engine_rpm = 1600.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w2 = {0, 0, 0, 0, 0, 0, 1, 0, 1, true, MARINE_PT_REASON_OK};
    check_decision("ring-t2-link-down", d, &w2);
    st = d.next_state;
    expect_u32("ring-t2", "record_seq", st.record_seq, 1);
    expect_double("ring-t2", "record ts", st.ring[0].ts_s, 2.0);
    expect_double("ring-t2", "record rpm", st.ring[0].rpm, 1600.0);
    expect_int("ring-t2", "record alarm", st.ring[0].alarm, 0);

    in = base_input();
    in.link_up = 0.0;
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w3 = {1, 1, 0, 0, 0, 1, 2, 0, 2, true, MARINE_PT_REASON_OK};
    check_decision("ring-t3-warn", d, &w3);
    st = d.next_state;

    in = base_input();
    in.link_up = 0.0;
    in.engine_rpm = 2500.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w4 = {2, 2, 0, 0, 0, 1, 3, 0, 3, true, MARINE_PT_REASON_OK};
    check_decision("ring-t4-critical", d, &w4);
    st = d.next_state;

    in = base_input();
    in.link_up = 0.0;
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w5 = {1, 1, 0, 0, 0, 1, 4, 0, 4, true, MARINE_PT_REASON_OK};
    check_decision("ring-t5-warn", d, &w5);
    st = d.next_state;

    in = base_input();
    in.link_up = 0.0;
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w6 = {1, 1, 0, 0, 0, 1, 4, 1, 4, true, MARINE_PT_REASON_OK};
    check_decision("ring-t6-overwrite1", d, &w6);
    st = d.next_state;

    in = base_input();
    in.link_up = 0.0;
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w7 = {1, 1, 0, 0, 0, 1, 4, 2, 4, true, MARINE_PT_REASON_OK};
    check_decision("ring-t7-overwrite2", d, &w7);
    st = d.next_state;

    in = base_input();
    in.link_up = 1.0;
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w8 = {1, 1, 0, 0, 0, 1, 4, 2, 5, true, MARINE_PT_REASON_OK};
    check_decision("ring-t8-recover", d, &w8);
    st = d.next_state;

    marine_pt_event_t ev;
    if (!marine_pt_event_read(&st, 4, &ev)) {
        fprintf(stderr, "FAIL link_up event slot 4 unreadable\n");
        failures++;
    } else {
        expect_u32("link_up event", "seq", ev.seq, 5);
        expect_int("link_up event", "type", ev.type,
                   MARINE_PT_EVENT_LINK_UP);
        expect_int("link_up event", "alarm", ev.alarm, 1);
        expect_int("link_up event", "param", ev.param, MARINE_PT_PARAM_RPM);
        expect_double("link_up event", "value", ev.value, 4.0);
        expect_double("link_up event", "ts", ev.ts_s, 8.0);
    }

    const uint32_t want_seq[4] = {3, 4, 5, 6};
    const uint32_t want_ts[4] = {4, 5, 6, 7};
    const double want_rpm[4] = {2500.0, 1900.0, 1900.0, 1900.0};
    const int want_alarm[4] = {2, 1, 1, 1};
    for (int i = 0; i < 4; i++) {
        marine_pt_record_t rec;
        memset(&rec, 0, sizeof(rec));
        if (!marine_pt_ring_drain(&st, &rec)) {
            fprintf(stderr, "FAIL drain %d returned false\n", i);
            failures++;
            break;
        }
        expect_u32("drain", "seq", rec.seq, want_seq[i]);
        expect_double("drain", "ts", rec.ts_s, (double)want_ts[i]);
        expect_double("drain", "rpm", rec.rpm, want_rpm[i]);
        expect_int("drain", "alarm", rec.alarm, want_alarm[i]);
        if (i > 0) {
            expect_u32("drain", "seq continuity", rec.seq,
                       want_seq[i - 1] + 1u);
        }
    }
    marine_pt_record_t extra;
    expect_bool("drain", "empty ring returns false",
                marine_pt_ring_drain(&st, &extra), false);
    expect_u32("drain", "ring_count after drain", st.ring_count, 0);

    in = base_input();
    in.link_up = 1.0;
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(&cfg, &st, &in);
    want_t w9 = {1, 1, 0, 0, 0, 1, 0, 2, 5, true, MARINE_PT_REASON_OK};
    check_decision("ring-t9-after-drain", d, &w9);
    expect_double("ring-t9", "now_s", d.next_state.now_s, 9.0);

    /* drain API argument faults */
    expect_bool("drain", "NULL state", marine_pt_ring_drain(NULL, &extra),
                false);
    expect_bool("drain", "NULL out", marine_pt_ring_drain(&st, NULL), false);
    marine_pt_state_t uninit;
    memset(&uninit, 0, sizeof(uninit));
    expect_bool("drain", "uninit state",
                marine_pt_ring_drain(&uninit, &extra), false);
}

/* Black-box atomicity: two events from ticks 2 and 3. Slot 0 alarm_change
 * (seq1, ts2, value1900), slot 1 link_down (seq2, ts3, value backlog 1).
 * Half-written cases on a copy are rejected:
 *  - commit flag cleared -> not landed;
 *  - payload corrupted after commit (value or ts) -> CRC mismatch -> reject.
 * Unused slot 2 (never committed) and out-of-range slot are rejected. */
static void test_blackbox_atomicity(void) {
    const marine_pt_config_t *cfg = &marine_pt_default_config;
    marine_pt_state_t st;
    marine_pt_input_t in;
    marine_pt_decision_t d;
    marine_pt_state_init(&st);

    /* t1 normal link up: no events, ring empty. */
    in = base_input();
    d = marine_pt_evaluate(cfg, &st, &in);
    st = d.next_state;
    expect_u32("bb-t1", "events", st.event_count, 0u);

    /* t2 warn link up -> ALARM_CHANGE slot 0. */
    in = base_input();
    in.engine_rpm = 1900.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    st = d.next_state;
    expect_u32("bb-t2", "events", st.event_count, 1u);

    /* t3 warn link down -> ring seq1 then LINK_DOWN slot 1. */
    in = base_input();
    in.engine_rpm = 1900.0;
    in.link_up = 0.0;
    d = marine_pt_evaluate(cfg, &st, &in);
    st = d.next_state;
    expect_u32("bb-t3", "events", st.event_count, 2u);
    expect_u32("bb-t3", "backlog", st.ring_count, 1u);

    marine_pt_event_t ev;
    if (!marine_pt_event_read(&st, 0, &ev)) {
        fprintf(stderr, "FAIL bb slot0 must read\n");
        failures++;
    } else {
        expect_u32("bb slot0", "seq", ev.seq, 1u);
        expect_int("bb slot0", "type", ev.type, MARINE_PT_EVENT_ALARM_CHANGE);
        expect_double("bb slot0", "ts", ev.ts_s, 2.0);
        expect_double("bb slot0", "value", ev.value, 1900.0);
    }
    if (!marine_pt_event_read(&st, 1, &ev)) {
        fprintf(stderr, "FAIL bb slot1 must read\n");
        failures++;
    } else {
        expect_u32("bb slot1", "seq", ev.seq, 2u);
        expect_int("bb slot1", "type", ev.type, MARINE_PT_EVENT_LINK_DOWN);
        expect_double("bb slot1", "ts", ev.ts_s, 3.0);
        expect_double("bb slot1", "value", ev.value, 1.0);
    }

    /* Half-written: payload in place but commit flag not yet set. */
    marine_pt_state_t half = st;
    half.events[0].committed = false;
    expect_bool("bb", "half-written commit=0 rejected",
                marine_pt_event_read(&half, 0, &ev), false);

    /* Corrupted payload with stale CRC: value tampered. */
    marine_pt_state_t bad = st;
    bad.events[0].event.value += 1.0;
    expect_bool("bb", "CRC mismatch (value) rejected",
                marine_pt_event_read(&bad, 0, &ev), false);

    /* Corrupted timestamp with stale CRC. */
    bad = st;
    bad.events[1].event.ts_s += 1.0;
    expect_bool("bb", "CRC mismatch (ts) rejected",
                marine_pt_event_read(&bad, 1, &ev), false);

    /* Corrupted seq/type. */
    bad = st;
    bad.events[1].event.seq = 99u;
    expect_bool("bb", "CRC mismatch (seq) rejected",
                marine_pt_event_read(&bad, 1, &ev), false);

    /* Never-used slot 2 (committed false) and out-of-range slot. */
    expect_bool("bb", "unused slot rejected",
                marine_pt_event_read(&st, 2, &ev), false);
    expect_bool("bb", "slot out of range rejected",
                marine_pt_event_read(&st, MARINE_PT_EVENT_SLOTS, &ev),
                false);
    expect_bool("bb", "NULL state rejected",
                marine_pt_event_read(NULL, 0, &ev), false);
    expect_bool("bb", "NULL out rejected",
                marine_pt_event_read(&st, 0, NULL), false);
    marine_pt_state_t bb_uninit;
    memset(&bb_uninit, 0, sizeof(bb_uninit));
    expect_bool("bb", "uninit state rejected",
                marine_pt_event_read(&bb_uninit, 0, &ev), false);

    /* CRC helper determinism and NULL guard. */
    marine_pt_event_t e1 = st.events[0].event;
    if (marine_pt_event_crc16(&e1) != st.events[0].crc16) {
        fprintf(stderr, "FAIL CRC helper mismatch\n");
        failures++;
    }
    e1.value += 1.0;
    if (marine_pt_event_crc16(&e1) == st.events[0].crc16) {
        fprintf(stderr, "FAIL CRC did not change on payload change\n");
        failures++;
    }
    expect_int("crc", "NULL returns 0", marine_pt_event_crc16(NULL), 0);
}

static void expect_fail_fresh(const char *name, const marine_pt_config_t *cfg,
                              const marine_pt_input_t *in,
                              marine_pt_reason_t want_reason) {
    marine_pt_state_t st;
    marine_pt_state_init(&st);
    marine_pt_decision_t d = marine_pt_evaluate(cfg, &st, in);
    want_t w = {3, 0, 0, 0, 0, 0, 0, 0, 0, false, want_reason};
    /* Fresh state's first runtime data fault is one DATA_INVALID edge, but
     * for quality/stale/range; ARG/CONFIG paths do not black-box. */
    if (want_reason == MARINE_PT_REASON_QUALITY ||
        want_reason == MARINE_PT_REASON_STALE ||
        want_reason == MARINE_PT_REASON_RANGE) {
        w.event_count = 1;
    }
    check_decision(name, d, &w);
    expect_double(name, "now_s preserved", d.next_state.now_s, 0.0);
    expect_u32(name, "ring preserved", d.next_state.ring_count, 0);
}

/* Negative class 1: stale / quality / bad J1939 sample gating. */
static void test_negative_stale_and_quality(void) {
    const marine_pt_config_t *cfg = &marine_pt_default_config;
    marine_pt_input_t in;

    in = base_input();
    in.data_age_s = 61.0;
    expect_fail_fresh("neg-stale-61", cfg, &in, MARINE_PT_REASON_STALE);

    in = base_input();
    in.quality_good = false;
    expect_fail_fresh("neg-quality-bad", cfg, &in, MARINE_PT_REASON_QUALITY);

    /* age == max_age is still fresh (inclusive bound). */
    marine_pt_state_t st;
    marine_pt_state_init(&st);
    in = base_input();
    in.data_age_s = 60.0;
    marine_pt_decision_t d = marine_pt_evaluate(cfg, &st, &in);
    want_t w = {0, 0, 0, 0, 0, 0, 0, 0, 0, true, MARINE_PT_REASON_OK};
    check_decision("boundary-age-60", d, &w);
}

/* Negative class 2: dirty data (NaN/Inf/out-of-range). */
static void test_negative_dirty_data(void) {
    const marine_pt_config_t *cfg = &marine_pt_default_config;
    marine_pt_input_t in;

    in = base_input();
    in.engine_rpm = NAN;
    expect_fail_fresh("dirty-rpm-nan", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.torque_pct = INFINITY;
    expect_fail_fresh("dirty-torque-inf", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.coolant_temp_c = NAN;
    expect_fail_fresh("dirty-coolant-nan", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.oil_press_kpa = -INFINITY;
    expect_fail_fresh("dirty-oil-inf", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.link_up = NAN;
    expect_fail_fresh("dirty-link-nan", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.dt_s = NAN;
    expect_fail_fresh("dirty-dt-nan", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.data_age_s = NAN;
    expect_fail_fresh("dirty-age-nan", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.engine_rpm = 10001.0;
    expect_fail_fresh("dirty-rpm-high", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.engine_rpm = -1.0;
    expect_fail_fresh("dirty-rpm-neg", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.torque_pct = 100.1;
    expect_fail_fresh("dirty-torque-high", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.torque_pct = -0.1;
    expect_fail_fresh("dirty-torque-neg", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.coolant_temp_c = 150.1;
    expect_fail_fresh("dirty-coolant-high", cfg, &in,
                      MARINE_PT_REASON_RANGE);

    in = base_input();
    in.coolant_temp_c = -40.1;
    expect_fail_fresh("dirty-coolant-low", cfg, &in,
                      MARINE_PT_REASON_RANGE);

    in = base_input();
    in.oil_press_kpa = -0.1;
    expect_fail_fresh("dirty-oil-neg", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.oil_press_kpa = 1000.1;
    expect_fail_fresh("dirty-oil-high", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.link_up = 0.5;
    expect_fail_fresh("dirty-link-half", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.dt_s = 0.0;
    expect_fail_fresh("dirty-dt-zero", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.dt_s = 3601.0;
    expect_fail_fresh("dirty-dt-high", cfg, &in, MARINE_PT_REASON_RANGE);

    in = base_input();
    in.data_age_s = -1.0;
    expect_fail_fresh("dirty-age-neg", cfg, &in, MARINE_PT_REASON_RANGE);

    /* Valid boundary values are accepted (10000 rpm, 150 degC etc.). */
    marine_pt_state_t st;
    marine_pt_state_init(&st);
    in = base_input();
    in.engine_rpm = 10000.0;
    in.torque_pct = 100.0;
    in.coolant_temp_c = 150.0;
    in.oil_press_kpa = 1000.0;
    in.dt_s = 3600.0;
    in.data_age_s = 60.0;
    marine_pt_decision_t d = marine_pt_evaluate(cfg, &st, &in);
    want_t w = {2, 2, 2, 2, 0, 1, 0, 0, 1, true, MARINE_PT_REASON_OK};
    check_decision("boundary-max-values", d, &w);
}

static void expect_config_invalid(const char *name,
                                  const marine_pt_config_t *cfg) {
    if (marine_pt_config_valid(cfg)) {
        fprintf(stderr, "FAIL %s: config should be invalid\n", name);
        failures++;
    }
    marine_pt_state_t st;
    marine_pt_state_init(&st);
    marine_pt_input_t in = base_input();
    marine_pt_decision_t d = marine_pt_evaluate(cfg, &st, &in);
    want_t w = {3, 0, 0, 0, 0, 0, 0, 0, 0, false, MARINE_PT_REASON_CONFIG};
    check_decision(name, d, &w);
}

/* Negative class 3: config inversion / bounds / capacity / NULL / uninit. */
static void test_negative_config_and_args(void) {
    const marine_pt_config_t *def = &marine_pt_default_config;
    marine_pt_config_t cfg;

    cfg = *def;
    cfg.rpm_warn = 2500.0;
    cfg.rpm_crit = 2400.0;
    expect_config_invalid("cfg-rpm-inverted", &cfg);

    cfg = *def;
    cfg.rpm_crit = 10001.0;
    cfg.max_rpm = 10000.0;
    expect_config_invalid("cfg-rpm-crit-above-max", &cfg);

    cfg = *def;
    cfg.rpm_hyst = 1800.0;
    expect_config_invalid("cfg-rpm-hyst-no-ok-band", &cfg);

    cfg = *def;
    cfg.torque_warn = 96.0;
    cfg.torque_crit = 95.0;
    expect_config_invalid("cfg-torque-inverted", &cfg);

    cfg = *def;
    cfg.torque_crit = 101.0;
    expect_config_invalid("cfg-torque-crit-above-max", &cfg);

    cfg = *def;
    cfg.coolant_warn = 100.0;
    cfg.coolant_crit = 100.0;
    expect_config_invalid("cfg-coolant-inverted", &cfg);

    cfg = *def;
    cfg.coolant_hyst = 140.0;
    expect_config_invalid("cfg-coolant-hyst-no-ok-band", &cfg);

    cfg = *def;
    cfg.min_coolant_c = 150.0;
    cfg.max_coolant_c = 150.0;
    expect_config_invalid("cfg-coolant-range-inverted", &cfg);

    cfg = *def;
    cfg.oil_warn_kpa = 200.0;
    cfg.oil_crit_kpa = 200.0;
    expect_config_invalid("cfg-oil-inverted", &cfg);

    cfg = *def;
    cfg.oil_warn_kpa = 150.0;
    cfg.oil_crit_kpa = 200.0;
    expect_config_invalid("cfg-oil-warn-below-crit", &cfg);

    cfg = *def;
    cfg.oil_hyst_kpa = 650.0;
    expect_config_invalid("cfg-oil-hyst-no-ok-band", &cfg);

    cfg = *def;
    cfg.min_oil_kpa = -1.0;
    expect_config_invalid("cfg-oil-min-negative", &cfg);

    cfg = *def;
    cfg.ring_capacity = 0u;
    expect_config_invalid("cfg-ring-zero", &cfg);

    cfg = *def;
    cfg.ring_capacity = MARINE_PT_RING_MAX + 1u;
    expect_config_invalid("cfg-ring-too-big", &cfg);

    cfg = *def;
    cfg.max_age_s = 0.0;
    expect_config_invalid("cfg-max-age-zero", &cfg);

    cfg = *def;
    cfg.max_dt_s = 0.0;
    expect_config_invalid("cfg-max-dt-zero", &cfg);

    cfg = *def;
    cfg.rpm_warn = NAN;
    expect_config_invalid("cfg-nan", &cfg);

    cfg = *def;
    cfg.ring_capacity = 1u;
    if (!marine_pt_config_valid(&cfg)) {
        fprintf(stderr, "FAIL ring_capacity=1 must be valid\n");
        failures++;
    }

    /* NULL cfg via evaluate. */
    marine_pt_state_t st;
    marine_pt_state_init(&st);
    marine_pt_input_t in = base_input();
    marine_pt_decision_t d = marine_pt_evaluate(NULL, &st, &in);
    want_t wc = {3, 0, 0, 0, 0, 0, 0, 0, 0, false, MARINE_PT_REASON_CONFIG};
    check_decision("cfg-null", d, &wc);

    /* NULL input / NULL or uninitialised / tampered state -> ARG. */
    d = marine_pt_evaluate(def, &st, NULL);
    want_t wa = {3, 0, 0, 0, 0, 0, 0, 0, 0, false, MARINE_PT_REASON_ARG};
    check_decision("arg-null-input", d, &wa);

    d = marine_pt_evaluate(def, NULL, &in);
    check_decision("arg-null-state", d, &wa);

    marine_pt_state_t uninit;
    memset(&uninit, 0, sizeof(uninit));
    d = marine_pt_evaluate(def, &uninit, &in);
    check_decision("arg-uninit-state", d, &wa);

    marine_pt_state_t tampered;
    marine_pt_state_init(&tampered);
    tampered.magic = 0xDEADBEEFu;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-bad-magic", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.rpm_state = (marine_pt_param_state_t)7;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-bad-param-state", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.ring_cap = MARINE_PT_RING_MAX;
    tampered.ring_head = MARINE_PT_RING_MAX;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-ring-head-oob", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.ring_cap = MARINE_PT_RING_MAX;
    tampered.ring_count = MARINE_PT_RING_MAX + 1u;
    tampered.record_seq = MARINE_PT_RING_MAX + 1u;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-ring-count-oob", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.event_head = MARINE_PT_EVENT_SLOTS;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-event-head-oob", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.last_alarm = (marine_pt_alarm_t)3;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-last-alarm-bad", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.now_s = NAN;
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-now-nan", d, &wa);

    marine_pt_state_init(&tampered);
    tampered.ring_cap = 64u; /* config default is 128 -> mismatch */
    d = marine_pt_evaluate(def, &tampered, &in);
    check_decision("arg-ring-cap-mismatch", d, &wa);

    /* Uninit state must not have been polluted by failed evaluations. */
    expect_u32("arg", "uninit state untouched", uninit.magic, 0u);
    expect_u32("arg", "uninit event_count", uninit.event_count, 0u);
}

int main(void) {
    test_defaults_and_names();
    test_alarm_sequence_and_hysteresis();
    test_fail_closed_preserves_state();
    test_weak_link_ring_and_drain();
    test_blackbox_atomicity();
    test_negative_stale_and_quality();
    test_negative_dirty_data();
    test_negative_config_and_args();

    if (failures) {
        fprintf(stderr, "marine-powertrain-pack tests FAILED: %d failure(s)\n",
                failures);
        return 1;
    }
    printf("marine-powertrain-pack tests passed\n");
    return 0;
}
