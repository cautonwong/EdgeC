/* carbon-metering-pack host test (gcc-run, no SDK, no heap).
 *
 * Hand-computed accounting assertions for the pure core:
 *   1. 06:00 baseline (all deltas zero),
 *   2. 06:30 valley deltas -> carbon 19.5 kg,
 *   3. 08:00 flat +10 kWh -> carbon 24.5 kg,
 *   4. 10:30 peak +20 kWh / water +1 / gas +0.5 -> carbon 35.75 kg,
 *   5. report seq=1 fields + JSON serialisation + small-buffer -1,
 *   6. jump rejection + recovery from the old baseline + negative delta,
 *   7. clock rollback / equal timestamp rejection,
 *   8. bad data rejection (NaN, negative, bad quality, disabled/OOB channel),
 *   9. configuration validation failures leave the state invalid (fail-closed),
 *  10. report queue full: 20 reports -> depth 16, dropped 4, oldest dropped,
 *  11. retransmit semantics: peek is idempotent, pop advances the head,
 *  12. TOU boundary: 23:59 flat vs next-day 00:30 valley.
 *
 * JSON convention: numbers are formatted with %.4f; this test parses numeric
 * fields with strtod and compares with a tolerance of 1e-4, and checks the
 * schema/factor_source strings with exact substrings.  All expected values
 * below are derived by hand from the design spec, not from implementation
 * output.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "carbon_metering.h"

/* 2027-01-01 00:00 +08:00 in Unix seconds (given by the spec). */
#define LOCAL_DAY0 1798732800ULL

static int g_failures;

static uint64_t ts_at(uint64_t local_sec) {
    return (LOCAL_DAY0 + local_sec) * 1000ULL;
}

static void expect_true(const char *name, int ok) {
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        g_failures++;
    }
}

static void expect_near(const char *name, double got, double want) {
    if (!(fabs(got - want) <= 1e-4)) {
        fprintf(stderr, "FAIL %s: got %.9f want %.9f\n", name, got, want);
        g_failures++;
    }
}

static void expect_u64(const char *name, uint64_t got, uint64_t want) {
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %llu want %llu\n", name,
                (unsigned long long)got, (unsigned long long)want);
        g_failures++;
    }
}

static void expect_status(const char *name, cm_sample_status_t got,
                          cm_sample_status_t want) {
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %s want %s\n", name,
                cm_sample_status_name(got), cm_sample_status_name(want));
        g_failures++;
    }
}

static const char *json_field(const char *json, const char *key) {
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    const char *p = strstr(json, pattern);
    return p ? p + strlen(pattern) : NULL;
}

static void expect_json_num(const char *name, const char *json, const char *key,
                            double want) {
    const char *p = json_field(json, key);
    if (!p) {
        fprintf(stderr, "FAIL %s: missing JSON field %s\n", name, key);
        g_failures++;
        return;
    }
    char *end = NULL;
    double got = strtod(p, &end);
    if (end == p || !(fabs(got - want) <= 1e-4)) {
        fprintf(stderr, "FAIL %s: %s got %.9f want %.9f\n", name, key, got,
                want);
        g_failures++;
    }
}

static void expect_json_str(const char *name, const char *json,
                            const char *key, const char *want) {
    const char *p = json_field(json, key);
    size_t n = strlen(want);
    if (!p || *p != '"' || strncmp(p + 1, want, n) != 0 ||
        p[1 + n] != '"') {
        fprintf(stderr, "FAIL %s: %s mismatch (want \"%s\")\n", name, key,
                want);
        g_failures++;
    }
}

static void feed_all_5(cm_state_t *st, uint64_t ts, double e1, double e2,
                       double water, double gas, double heat) {
    expect_status("feed elec1", cm_sample(st, 0, e1, ts, true),
                  CM_SAMPLE_ACCEPTED);
    expect_status("feed elec2", cm_sample(st, 1, e2, ts, true),
                  CM_SAMPLE_ACCEPTED);
    expect_status("feed water", cm_sample(st, 2, water, ts, true),
                  CM_SAMPLE_ACCEPTED);
    expect_status("feed gas", cm_sample(st, 3, gas, ts, true),
                  CM_SAMPLE_ACCEPTED);
    expect_status("feed heat", cm_sample(st, 4, heat, ts, true),
                  CM_SAMPLE_ACCEPTED);
}

static void expect_cfg_fail(const char *name, const cm_config_t *cfg,
                            cm_report_t *scratch) {
    cm_state_t bad;
    cm_init_status_t rc = cm_init(&bad, cfg);
    if (rc == CM_INIT_OK) {
        fprintf(stderr, "FAIL %s: cm_init accepted invalid config\n", name);
        g_failures++;
    }
    expect_status(name, cm_sample(&bad, 0, 1.0, ts_at(0), true),
                  CM_SAMPLE_ERR_INVALID);
    expect_true(name, cm_make_report(&bad, ts_at(0), scratch) == -1);
    expect_true(name, cm_queue_depth(&bad) == 0);
    expect_true(name, cm_queue_peek(&bad, scratch) == -1);
    expect_true(name, cm_queue_pop(&bad) == -1);
    printf("  cfg-reject %s: init_rc=%d sample=%s report=-1\n", name,
           (int)rc, cm_sample_status_name(CM_SAMPLE_ERR_INVALID));
}

/* ---- items 1-4: TOU accumulation (baseline, valley, flat, peak) -------- */
static void test_tou_accumulation(cm_state_t *st) {
    /* ---- 1. baseline at 06:00 (21600 s local) -------------------------- */
    expect_true("init default", cm_init(st, NULL) == CM_INIT_OK);
    expect_true("init default valid", st->valid);
    expect_status("baseline e1", cm_sample(st, 0, 1000.0, ts_at(21600), true),
                  CM_SAMPLE_BASELINE);
    expect_status("baseline e2", cm_sample(st, 1, 500.0, ts_at(21600), true),
                  CM_SAMPLE_BASELINE);
    expect_status("baseline water",
                  cm_sample(st, 2, 100.0, ts_at(21600), true),
                  CM_SAMPLE_BASELINE);
    expect_status("baseline gas", cm_sample(st, 3, 50.0, ts_at(21600), true),
                  CM_SAMPLE_BASELINE);
    expect_status("baseline heat",
                  cm_sample(st, 4, 10.0, ts_at(21600), true),
                  CM_SAMPLE_BASELINE);
    expect_near("t1 carbon", cm_carbon_total(st), 0.0);
    expect_near("t1 elec total", cm_kind_total(st, CM_KIND_ELEC), 0.0);
    expect_near("t1 elec valley",
                cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_VALLEY), 0.0);
    printf("1 baseline 06:00: elec=1000/500 water=100 gas=50 heat=10 "
           "carbon=%.4f all_deltas=0\n",
           cm_carbon_total(st));

    /* ---- 2. 06:30 valley: 1010/504/102/51/10.2 ------------------------- */
    feed_all_5(st, ts_at(23400), 1010.0, 504.0, 102.0, 51.0, 10.2);
    expect_near("t2 elec valley",
                cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_VALLEY), 14.0);
    expect_near("t2 elec total", cm_kind_total(st, CM_KIND_ELEC), 14.0);
    expect_near("t2 water", cm_kind_total(st, CM_KIND_WATER), 2.0);
    expect_near("t2 gas", cm_kind_total(st, CM_KIND_GAS), 1.0);
    expect_near("t2 heat", cm_kind_total(st, CM_KIND_HEAT), 0.2);
    /* 14*0.5 + 2*0.25 + 1*2.0 + 0.2*50 = 7 + 0.5 + 2 + 10 = 19.5 kg */
    expect_near("t2 carbon", cm_carbon_total(st), 19.5);
    printf("2 06:30 valley: elec_valley=%.4f water=%.4f gas=%.4f heat=%.4f "
           "carbon=%.4f\n",
           cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_VALLEY),
           cm_kind_total(st, CM_KIND_WATER), cm_kind_total(st, CM_KIND_GAS),
           cm_kind_total(st, CM_KIND_HEAT), cm_carbon_total(st));

    /* ---- 3. 08:00 flat: elec1 1020 (+10), others delta 0 ---------------- */
    feed_all_5(st, ts_at(28800), 1020.0, 504.0, 102.0, 51.0, 10.2);
    expect_near("t3 elec flat",
                cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_FLAT), 10.0);
    /* 19.5 + 10*0.5 = 24.5 kg */
    expect_near("t3 carbon", cm_carbon_total(st), 24.5);
    printf("3 08:00 flat: elec_flat=%.4f carbon=%.4f\n",
           cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_FLAT),
           cm_carbon_total(st));

    /* ---- 4. 10:30 peak: elec1 1040 (+20), water 103 (+1), gas 51.5 ----- */
    feed_all_5(st, ts_at(37800), 1040.0, 504.0, 103.0, 51.5, 10.2);
    expect_near("t4 elec peak",
                cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK), 20.0);
    expect_near("t4 elec total", cm_kind_total(st, CM_KIND_ELEC), 44.0);
    expect_near("t4 water", cm_kind_total(st, CM_KIND_WATER), 3.0);
    expect_near("t4 gas", cm_kind_total(st, CM_KIND_GAS), 1.5);
    expect_near("t4 heat", cm_kind_total(st, CM_KIND_HEAT), 0.2);
    /* 24.5 + 20*0.5 + 1*0.25 + 0.5*2.0 = 24.5 + 10 + 0.25 + 1 = 35.75 kg */
    expect_near("t4 carbon", cm_carbon_total(st), 35.75);
    printf("4 10:30 peak: elec_peak=%.4f elec_total=%.4f water=%.4f "
           "gas=%.4f heat=%.4f carbon=%.4f\n",
           cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK),
           cm_kind_total(st, CM_KIND_ELEC),
           cm_kind_total(st, CM_KIND_WATER), cm_kind_total(st, CM_KIND_GAS),
           cm_kind_total(st, CM_KIND_HEAT), cm_carbon_total(st));
}

/* ---- item 5: report seq=1, JSON serialisation, queue pop --------------- */
static void test_report_and_json(cm_state_t *st) {
    cm_report_t rep;
    cm_report_t peek;
    /* Static scratch: the test binary is single-threaded and this function
     * runs once from main, so no reentrancy.  Must stay a distinct buffer
     * from `exact` below (json's content is printed after the exact-cap
     * probes).  Static keeps 640 B off the stack (stack_usage guard). */
    static char json[640];

    expect_true("make report seq1", cm_make_report(st, ts_at(37800), &rep) == 0);
    expect_u64("rep seq", rep.seq, 1);
    expect_u64("rep ts_ms", rep.ts_ms, ts_at(37800));
    expect_near("rep elec peak", rep.elec_peak_kwh, 20.0);
    expect_near("rep elec flat", rep.elec_flat_kwh, 10.0);
    expect_near("rep elec valley", rep.elec_valley_kwh, 14.0);
    expect_near("rep elec total", rep.elec_total_kwh, 44.0);
    expect_near("rep water", rep.water_m3, 3.0);
    expect_near("rep gas", rep.gas_m3, 1.5);
    expect_near("rep heat", rep.heat_gj, 0.2);
    expect_near("rep carbon", rep.carbon_kg_total, 35.75);
    expect_u64("rep dropped", rep.dropped_reports, 0);
    expect_u64("rep rej jump", rep.rejected_jump, 0);
    expect_u64("rep rej clock", rep.rejected_clock, 0);
    expect_u64("rep rej bad", rep.rejected_bad, 0);
    expect_true("rep queued==1", rep.queued == 1);
    expect_true("queue depth 1", cm_queue_depth(st) == 1);
    expect_true("peek seq1", cm_queue_peek(st, &peek) == 0 && peek.seq == 1);

    int need = cm_report_json(&rep, json, sizeof(json));
    expect_true("json fits", need > 0 && (size_t)need == strlen(json));
    expect_json_str("json schema", json, "schema", "carbon-metering-pack/v1");
    expect_json_str("json factor_source", json, "factor_source",
                    "placeholder-config");
    expect_json_num("json seq", json, "seq", 1.0);
    expect_json_num("json ts_ms", json, "ts_ms", (double)ts_at(37800));
    expect_json_num("json peak", json, "elec_peak_kwh", 20.0);
    expect_json_num("json flat", json, "elec_flat_kwh", 10.0);
    expect_json_num("json valley", json, "elec_valley_kwh", 14.0);
    expect_json_num("json total", json, "elec_total_kwh", 44.0);
    expect_json_num("json water", json, "water_m3", 3.0);
    expect_json_num("json gas", json, "gas_m3", 1.5);
    expect_json_num("json heat", json, "heat_gj", 0.2);
    expect_json_num("json carbon", json, "carbon_kg_total", 35.75);
    expect_json_num("json dropped", json, "dropped_reports", 0.0);
    expect_json_num("json rej jump", json, "rejected_jump", 0.0);
    expect_json_num("json rej clock", json, "rejected_clock", 0.0);
    expect_json_num("json rej bad", json, "rejected_bad", 0.0);
    expect_true("small cap 16 rejected",
                cm_report_json(&rep, json, 16) == -1);
    expect_true("cap 0 rejected", cm_report_json(&rep, json, 0) == -1);
    expect_true("null buf rejected", cm_report_json(&rep, NULL, 64) == -1);
    {
        /* Static scratch, same single-threaded/once semantics as `json`
         * above; distinct buffer so the json probes stay independent. */
        static char exact[640];
        /* need is the JSON byte length without NUL, so cap must exceed it. */
        expect_true("cap need+1 works",
                    cm_report_json(&rep, exact, (size_t)need + 1) == need);
        expect_true("cap need rejected",
                    cm_report_json(&rep, exact, (size_t)need) == -1);
        expect_true("cap need-1 rejected",
                    cm_report_json(&rep, exact, (size_t)need - 1) == -1);
    }
    printf("5 report seq=1: peak=%.4f flat=%.4f valley=%.4f total=%.4f "
           "water=%.4f gas=%.4f heat=%.4f carbon=%.4f dropped=%llu "
           "json_len=%d json=%s\n",
           rep.elec_peak_kwh, rep.elec_flat_kwh, rep.elec_valley_kwh,
           rep.elec_total_kwh, rep.water_m3, rep.gas_m3, rep.heat_gj,
           rep.carbon_kg_total, (unsigned long long)rep.dropped_reports, need,
           json);

    /* Seq ledger: seq=1 was generated and is now popped/drained so the queue
     * is empty; the next generated report will be seq=2. */
    expect_true("pop seq1", cm_queue_pop(st) == 0);
    expect_true("queue empty after pop", cm_queue_depth(st) == 0);
    expect_true("empty peek error", cm_queue_peek(st, &peek) == -1);
    expect_true("empty pop error", cm_queue_pop(st) == -1);
}

/* ---- items 6-8: jump / clock rollback / bad-data rejection ------------- */
static void test_rejections(cm_state_t *st) {
    /* ---- 6. jump rejection + recovery + negative delta ----------------- */
    /* 11:00 elec1=99999: delta 98959 > max_delta 1000 -> rejected_jump=1. */
    expect_status("jump 99999",
                  cm_sample(st, 0, 99999.0, ts_at(39600), true),
                  CM_SAMPLE_REJECTED_JUMP);
    expect_u64("jump counter 1", cm_rejected_jump_total(st), 1);
    expect_near("jump carbon unchanged", cm_carbon_total(st), 35.75);
    expect_near("jump elec unchanged",
                cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK), 20.0);
    /* 11:30 elec1=1045 compared with OLD baseline 1040 -> +5 peak. */
    expect_status("recover 1045",
                  cm_sample(st, 0, 1045.0, ts_at(41400), true),
                  CM_SAMPLE_ACCEPTED);
    expect_near("recover peak", cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK),
                25.0);
    expect_near("recover total", cm_kind_total(st, CM_KIND_ELEC), 49.0);
    /* 35.75 + 5*0.5 = 38.25 kg */
    expect_near("recover carbon", cm_carbon_total(st), 38.25);
    /* 11:40 elec1=100: delta -945 < 0 -> rejected_jump=2. */
    expect_status("negative delta",
                  cm_sample(st, 0, 100.0, ts_at(42000), true),
                  CM_SAMPLE_REJECTED_JUMP);
    expect_u64("jump counter 2", cm_rejected_jump_total(st), 2);
    expect_near("negative carbon unchanged", cm_carbon_total(st), 38.25);
    printf("6 jump/recover: rejected_jump=%llu peak=%.4f carbon=%.4f\n",
           (unsigned long long)cm_rejected_jump_total(st),
           cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK),
           cm_carbon_total(st));

    /* ---- 7. clock rollback (last accepted ts is 11:30 = 41400 s) ------- */
    expect_status("clock rollback",
                  cm_sample(st, 0, 1050.0, ts_at(39600), true),
                  CM_SAMPLE_REJECTED_CLOCK);
    expect_u64("clock counter 1", cm_rejected_clock_total(st), 1);
    expect_near("clock carbon unchanged", cm_carbon_total(st), 38.25);
    expect_status("clock equal ts",
                  cm_sample(st, 0, 1050.0, ts_at(41400), true),
                  CM_SAMPLE_REJECTED_CLOCK);
    expect_u64("clock counter 2", cm_rejected_clock_total(st), 2);
    expect_near("clock equal carbon unchanged", cm_carbon_total(st), 38.25);
    printf("7 clock rollback: rejected_clock=%llu carbon=%.4f\n",
           (unsigned long long)cm_rejected_clock_total(st),
           cm_carbon_total(st));

    /* ---- 8. bad data: NaN, -1, bad quality, disabled, OOB --------------- */
    expect_status("bad NaN", cm_sample(st, 0, NAN, ts_at(43200), true),
                  CM_SAMPLE_REJECTED_BAD);
    expect_status("bad negative", cm_sample(st, 0, -1.0, ts_at(43201), true),
                  CM_SAMPLE_REJECTED_BAD);
    expect_status("bad quality", cm_sample(st, 0, 1050.0, ts_at(43202), false),
                  CM_SAMPLE_REJECTED_BAD);
    expect_status("bad disabled ch7",
                  cm_sample(st, 7, 1.0, ts_at(43203), true),
                  CM_SAMPLE_REJECTED_BAD);
    expect_status("bad OOB ch99",
                  cm_sample(st, 99, 1.0, ts_at(43204), true),
                  CM_SAMPLE_REJECTED_BAD);
    expect_u64("bad counter 5", cm_rejected_bad_total(st), 5);
    expect_near("bad carbon unchanged", cm_carbon_total(st), 38.25);
    expect_near("bad peak unchanged",
                cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK), 25.0);
    printf("8 bad data: rejected_bad=%llu carbon=%.4f peak=%.4f\n",
           (unsigned long long)cm_rejected_bad_total(st),
           cm_carbon_total(st),
           cm_kind_tou_total(st, CM_KIND_ELEC, CM_TOU_PEAK));
}

/* ---- item 9: configuration errors fail closed --------------------------- */
static void test_config_errors(cm_state_t *st) {
    cm_report_t rep;
    {
        cm_config_t bad;
        int rc_total = 0;
        cm_init_status_t rc;

        bad = cm_default_config;
        bad.channel[0].factor_kg_per_unit = 0.0;
        expect_cfg_fail("factor=0", &bad, &rep);
        rc_total++;

        bad = cm_default_config;
        bad.channel[0].factor_kg_per_unit = -1.0;
        expect_cfg_fail("factor=-1", &bad, &rep);
        rc_total++;

        bad = cm_default_config;
        bad.channel[0].factor_kg_per_unit = NAN;
        expect_cfg_fail("factor=NaN", &bad, &rep);
        rc_total++;

        bad = cm_default_config;
        bad.channel[0].max_delta_per_sample = 0.0;
        expect_cfg_fail("max_delta=0", &bad, &rep);
        rc_total++;

        bad = cm_default_config;
        bad.tou[5] = (cm_tou_class_t)99;
        expect_cfg_fail("tou=99", &bad, &rep);
        rc_total++;

        bad = cm_default_config;
        bad.tz_offset_min = 9999;
        expect_cfg_fail("tz=9999", &bad, &rep);
        rc_total++;

        bad = cm_default_config;
        for (int ch = 0; ch < CM_CHANNELS; ch++) bad.channel[ch].enabled = false;
        expect_cfg_fail("all disabled", &bad, &rep);
        rc_total++;

        /* Invalid state after failure: a subsequent sample into a fresh bad
         * state must be rejected too (one more direct check). */
        bad = cm_default_config;
        bad.channel[2].factor_kg_per_unit = INFINITY;
        rc = cm_init(st, &bad);
        expect_true("factor=inf rejected", rc != CM_INIT_OK);
        expect_status("post-fail sample", cm_sample(st, 0, 1.0, ts_at(1), true),
                      CM_SAMPLE_ERR_INVALID);
        expect_true("post-fail report rejected",
                    cm_make_report(st, ts_at(1), &rep) == -1);
        printf("9 config errors: rejected=%d+1 (factor=0/-1/NaN/inf/max_delta=0/"
               "tou=99/tz=9999/all_disabled)\n",
               rc_total);
    }
}

/* ---- item 10: report queue overflow and drain --------------------------- */
static void test_queue_full(cm_state_t *st) {
    cm_report_t peek;
    /* The failed init in item 9 clobbered st; rebuild a fresh state here.
     * Seq ledger for item 10 (fresh state): reports are seq 1..20.  The first
     * 16 fill the queue (seq 1..16); seq 17 drops seq 1, seq 18 drops seq 2,
     * seq 19 drops seq 3, seq 20 drops seq 4 -> depth 16, dropped 4, head is
     * seq 20-15 = 5.  (Items 5 and 11 use their own seq accounts.) */
    expect_true("re-init for item10", cm_init(st, NULL) == CM_INIT_OK);
    for (int i = 0; i < 20; i++) {
        expect_true("make report item10",
                    cm_make_report(st, ts_at(43210) + (uint64_t)i * 1000ULL,
                                   NULL) == 0);
    }
    {
        uint64_t total_seq = cm_latest_seq(st);
        expect_u64("item10 total seq", total_seq, 20);
        expect_true("item10 depth 16", cm_queue_depth(st) == 16);
        expect_u64("item10 dropped 4", cm_dropped_reports(st), 4);
        expect_true("item10 peek head", cm_queue_peek(st, &peek) == 0);
        expect_u64("item10 head seq = total-15", peek.seq, total_seq - 15);
        uint64_t head_before = peek.seq;
        expect_true("item10 pop ok", cm_queue_pop(st) == 0);
        expect_true("item10 depth 15", cm_queue_depth(st) == 15);
        expect_true("item10 next peek", cm_queue_peek(st, &peek) == 0);
        expect_u64("item10 head seq+1", peek.seq, head_before + 1);
        uint64_t last_seq = 0;
        unsigned long long last_dropped = 0;
        while (cm_queue_depth(st) > 0) {
            expect_true("item10 drain peek", cm_queue_peek(st, &peek) == 0);
            last_seq = peek.seq;
            last_dropped = (unsigned long long)peek.dropped_reports;
            expect_true("item10 drain pop", cm_queue_pop(st) == 0);
        }
        expect_u64("item10 last popped seq", last_seq, 20);
        expect_u64("item10 last dropped snapshot", last_dropped, 4);
        expect_true("item10 empty peek", cm_queue_peek(st, &peek) == -1);
        expect_true("item10 empty pop", cm_queue_pop(st) == -1);
        printf("10 queue full: total_seq=%llu depth_after=16 dropped=4 "
               "head_seq=%llu pop_depth=15 next_head=%llu last_seq=%llu "
               "last_dropped=%llu empty_peek/pop=-1\n",
               (unsigned long long)total_seq, (unsigned long long)head_before,
               (unsigned long long)(head_before + 1),
               (unsigned long long)last_seq, last_dropped);
    }
}

/* ---- item 11: retransmit semantics (independent state) ------------------ */
static void test_retransmit(void) {
    {
        cm_state_t rt;
        cm_report_t peek;
        expect_true("item11 init", cm_init(&rt, NULL) == CM_INIT_OK);
        expect_true("item11 make1", cm_make_report(&rt, ts_at(21600), NULL) == 0);
        expect_true("item11 make2", cm_make_report(&rt, ts_at(23400), NULL) == 0);
        expect_true("item11 depth 2", cm_queue_depth(&rt) == 2);
        expect_true("item11 peek twice a", cm_queue_peek(&rt, &peek) == 0 &&
                                                   peek.seq == 1);
        expect_true("item11 peek twice b", cm_queue_peek(&rt, &peek) == 0 &&
                                                   peek.seq == 1);
        expect_true("item11 depth still 2", cm_queue_depth(&rt) == 2);
        expect_true("item11 pop1", cm_queue_pop(&rt) == 0);
        expect_true("item11 next peek seq2", cm_queue_peek(&rt, &peek) == 0 &&
                                                    peek.seq == 2);
        expect_true("item11 pop2", cm_queue_pop(&rt) == 0);
        expect_true("item11 empty", cm_queue_depth(&rt) == 0 &&
                                        cm_queue_peek(&rt, &peek) == -1);
        printf("11 retransmit: peek1=1 peek2=1 pop->head=2 pop->empty(-1)\n");
    }
}

/* ---- item 12: TOU boundary 23:59 flat vs next-day 00:30 valley ---------- */
static void test_tou_boundary(void) {
    {
        cm_state_t b;
        expect_true("item12 init", cm_init(&b, NULL) == CM_INIT_OK);
        /* 23:00 local = 82800 s baseline for channel 1 (ELEC2). */
        expect_status("item12 baseline",
                      cm_sample(&b, 1, 500.0, ts_at(82800), true),
                      CM_SAMPLE_BASELINE);
        /* 23:59 local = 86340 s, +2 kWh -> flat (hour 23 is flat). */
        expect_status("item12 23:59",
                      cm_sample(&b, 1, 502.0, ts_at(86340), true),
                      CM_SAMPLE_ACCEPTED);
        expect_near("item12 flat 2",
                    cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_FLAT), 2.0);
        expect_near("item12 valley 0",
                    cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_VALLEY), 0.0);
        /* Next day 00:30 local = 86400 + 1800 = 88200 s, +2 kWh -> valley. */
        expect_status("item12 00:30",
                      cm_sample(&b, 1, 504.0, ts_at(88200), true),
                      CM_SAMPLE_ACCEPTED);
        expect_near("item12 flat 2 final",
                    cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_FLAT), 2.0);
        expect_near("item12 valley 2",
                    cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_VALLEY), 2.0);
        expect_near("item12 peak 0",
                    cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_PEAK), 0.0);
        expect_near("item12 elec total 4",
                    cm_kind_total(&b, CM_KIND_ELEC), 4.0);
        expect_near("item12 carbon 2", cm_carbon_total(&b), 2.0);
        printf("12 TOU boundary: 23:59->flat=%.4f next-day 00:30->valley=%.4f "
               "peak=%.4f total=%.4f carbon=%.4f\n",
               cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_FLAT),
               cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_VALLEY),
               cm_kind_tou_total(&b, CM_KIND_ELEC, CM_TOU_PEAK),
               cm_kind_total(&b, CM_KIND_ELEC), cm_carbon_total(&b));
    }
}

int main(void) {
    cm_state_t st;
    test_tou_accumulation(&st); /* items 1-4: initialises st */
    test_report_and_json(&st);  /* item 5 */
    test_rejections(&st);       /* items 6-8 */
    test_config_errors(&st);    /* item 9: leaves st invalid */
    test_queue_full(&st);       /* item 10: re-initialises st */
    test_retransmit();          /* item 11 */
    test_tou_boundary();        /* item 12 */

    if (g_failures) {
        fprintf(stderr, "carbon-metering-pack core test: %d failures\n",
                g_failures);
        return 1;
    }
    printf("carbon-metering-pack core test PASS\n");
    return 0;
}
