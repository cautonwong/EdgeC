/**
 * @file test_taiqu_algo.c
 * @brief 台区算法包单测 (TAIQU-001)：手算向量 + 已知注入小窗。
 * 期望值来自规格手算 (docs/evidence/TAIQU-001/spec.md)，不从实现反推。
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "taiqu_algo.h"

#define N 96 /* one day of 15-min intervals */

static void test_unbalance_hand_vectors(void **state) {
    (void)state;
    /* Balanced: epsilon 0, neutral 0. */
    assert_int_equal(taiqu_unbalance_permille(100000, 100000, 100000), 0);
    assert_int_equal(taiqu_neutral_ma(100000, 100000, 100000), 0);
    /* 120/100/80 A: avg 100, max dev 20 -> 200 permille (= 20.0%, same
     *口径 as dcu_calc_three_phase_unbalance). Neutral: sqrt(1200) A. */
    assert_int_equal(taiqu_unbalance_permille(120000, 100000, 80000), 200);
    assert_int_equal(taiqu_neutral_ma(120000, 100000, 80000), 34641);
    /* Single phase 90/0/0: avg 30, dev 60 -> 2000 permille; neutral = Ia. */
    assert_int_equal(taiqu_unbalance_permille(90000, 0, 0), 2000);
    assert_int_equal(taiqu_neutral_ma(90000, 0, 0), 90000);
    /* Zero current is safe. */
    assert_int_equal(taiqu_unbalance_permille(0, 0, 0), 0);
    assert_int_equal(taiqu_neutral_ma(0, 0, 0), 0);
}

/* Balanced window, supply = user / 0.97 (3% technical loss), 3 meters. */
static void fill_clean(taiqu_interval_t *intervals, int32_t wh[3][N], taiqu_meter_t *meters) {
    for (int t = 0; t < N; t++) {
        int32_t base = 400 + (t % 8) * 50;
        for (int m = 0; m < 3; m++) {
            wh[m][t] = base;
        }
        intervals[t].ia_ma = intervals[t].ib_ma = intervals[t].ic_ma = 100000;
        intervals[t].user_sum_wh = 3LL * base;
        intervals[t].supply_wh = intervals[t].user_sum_wh * 1000 / 970;
        intervals[t].valid = 1;
    }
    for (int m = 0; m < 3; m++) {
        meters[m].meter_id = 2000 + (uint32_t)m;
        meters[m].phase = (uint8_t)m;
        meters[m].active = 1;
        meters[m].wh = wh[m];
    }
}

static void test_clean_window_ok(void **state) {
    (void)state;
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    static taiqu_interval_t intervals[N];
    static int32_t wh[3][N];
    taiqu_meter_t meters[3];
    fill_clean(intervals, wh, meters);
    taiqu_anomaly_t anomalies[4];
    taiqu_report_t report;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, anomalies, 4, &report),
                     TAIQU_OK);
    assert_int_equal(report.unbalance_weighted_permille, 0);
    assert_int_equal(report.unbalance_verdict, TAIQU_VERDICT_OK);
    assert_int_equal(report.loss_verdict, TAIQU_VERDICT_OK);
    assert_true(report.residual_rate_permille >= -6 && report.residual_rate_permille <= 6);
    assert_int_equal(report.meters_flagged, 0);
    assert_int_equal(report.overall_verdict, TAIQU_VERDICT_OK);
    assert_int_equal(report.coverage_permille, 1000);
    assert_false(report.data_insufficient);
    /* Equal phase energy: each phase 333 permille (rounding), unknown 0. */
    assert_int_equal(report.phase_energy_share_permille[0], 333);
    assert_int_equal(report.phase_energy_share_permille[3], 0);
}

static void test_unbalanced_and_low_load_mask(void **state) {
    (void)state;
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    static taiqu_interval_t intervals[N];
    static int32_t wh[3][N];
    taiqu_meter_t meters[3];
    fill_clean(intervals, wh, meters);
    for (int t = 0; t < N; t++) {
        intervals[t].ia_ma = 145000; /* scales 1.45/1.00/0.70 -> eps 381 */
        intervals[t].ib_ma = 100000;
        intervals[t].ic_ma = 70000;
    }
    /* Half the window is near-zero load: masked, must not dilute stats. */
    for (int t = N / 2; t < N; t++) {
        intervals[t].ia_ma = 3000;
        intervals[t].ib_ma = 100;
        intervals[t].ic_ma = 100;
    }
    taiqu_report_t report;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, NULL, 0, &report), TAIQU_OK);
    assert_int_equal(report.unbalance_samples, N / 2);
    assert_int_equal(report.unbalance_masked_low_load, N / 2);
    assert_int_equal(report.unbalance_weighted_permille, 381);
    assert_int_equal(report.heavy_phase, 0);
    assert_int_equal(report.light_phase, 2);
    /* (145000-70000)/2 = 37500 mA suggested transfer. */
    assert_int_equal(report.suggested_transfer_ma, 37500);
    assert_int_equal(report.unbalance_verdict, TAIQU_VERDICT_ALARM);

    /* Data-driven: raising thresholds in config flips the verdict. */
    cfg.unbalance_warn_permille = 400;
    cfg.unbalance_alarm_permille = 500;
    cfg.exceed_share_warn_permille = 1001;
    cfg.exceed_share_alarm_permille = 1001;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, NULL, 0, &report), TAIQU_OK);
    assert_int_equal(report.unbalance_verdict, TAIQU_VERDICT_OK);
}

static void test_line_loss_residual_and_coverage(void **state) {
    (void)state;
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    static taiqu_interval_t intervals[N];
    static int32_t wh[3][N];
    taiqu_meter_t meters[3];
    fill_clean(intervals, wh, meters);
    /* Inject 8% unmetered: supply = user / 0.89 -> loss 110, residual 80. */
    for (int t = 0; t < N; t++) {
        intervals[t].supply_wh = intervals[t].user_sum_wh * 1000 / 890;
    }
    /* Drop 20% of samples: coverage 800 permille < 900 -> insufficient. */
    for (int t = 0; t < N; t += 5) {
        intervals[t].valid = 0;
    }
    taiqu_report_t report;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, NULL, 0, &report), TAIQU_OK);
    assert_true(report.loss_rate_permille >= 104 && report.loss_rate_permille <= 116);
    assert_true(report.residual_rate_permille >= 74 && report.residual_rate_permille <= 86);
    assert_int_equal(report.loss_verdict, TAIQU_VERDICT_ALARM);
    assert_true(report.data_insufficient);
    /* Alarm is not masked by insufficient data. */
    assert_int_equal(report.overall_verdict, TAIQU_VERDICT_ALARM);
}

static void test_anomaly_flags_and_topk(void **state) {
    (void)state;
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    static taiqu_interval_t intervals[N];
    static int32_t wh[6][N];
    taiqu_meter_t meters[6];
    for (int t = 0; t < N; t++) {
        intervals[t].ia_ma = intervals[t].ib_ma = intervals[t].ic_ma = 100000;
        intervals[t].valid = 1;
        wh[0][t] = t < N / 2 ? 1000 : 200;      /* DROP: -80% second half */
        wh[1][t] = 0;                           /* ZERO */
        wh[2][t] = 300;                         /* STUCK */
        wh[3][t] = (t == 50) ? 20000 : 400;     /* SPIKE */
        wh[4][t] = (t < 20) ? 800 : 20;         /* NIGHT (00:00-05:00) */
        wh[5][t] = (t % 10 == 0) ? -200 : 500;  /* REVERSE */
        int64_t user = 0;
        for (int m = 0; m < 6; m++) {
            user += wh[m][t];
        }
        intervals[t].user_sum_wh = user;
        intervals[t].supply_wh = user * 1000 / 970;
    }
    const uint32_t want_flags[6] = {TAIQU_FLAG_DROP, TAIQU_FLAG_ZERO, TAIQU_FLAG_STUCK,
                                    TAIQU_FLAG_SPIKE, TAIQU_FLAG_NIGHT, TAIQU_FLAG_REVERSE};
    for (int m = 0; m < 6; m++) {
        meters[m].meter_id = 3000 + (uint32_t)m;
        meters[m].phase = (uint8_t)(m % 3);
        meters[m].active = 1;
        meters[m].wh = wh[m];
    }
    taiqu_anomaly_t anomalies[6];
    taiqu_report_t report;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 6, anomalies, 6, &report),
                     TAIQU_OK);
    assert_int_equal(report.meters_flagged, 6);
    for (int m = 0; m < 6; m++) {
        int found = 0;
        for (int i = 0; i < 6; i++) {
            if (anomalies[i].meter_id == 3000u + (uint32_t)m) {
                assert_true((anomalies[i].flags & want_flags[m]) == want_flags[m]);
                found = 1;
            }
        }
        assert_true(found);
    }
    /* Sorted by score desc. */
    for (int i = 1; i < 6; i++) {
        assert_true(anomalies[i - 1].score >= anomalies[i].score);
    }
    /* Top-K truncation keeps the count honest. */
    taiqu_anomaly_t top2[2];
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 6, top2, 2, &report), TAIQU_OK);
    assert_int_equal(report.meters_flagged, 6);
    assert_int_equal(top2[0].score, report.anomaly_max_score);
}

static void test_invalid_inputs_rejected(void **state) {
    (void)state;
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    static taiqu_interval_t intervals[N];
    static int32_t wh[3][N];
    taiqu_meter_t meters[3];
    fill_clean(intervals, wh, meters);
    taiqu_report_t report;
    assert_int_equal(taiqu_analyze(NULL, intervals, N, meters, 3, NULL, 0, &report),
                     TAIQU_ERR_NULL);
    assert_int_equal(taiqu_analyze(&cfg, intervals, 0, meters, 3, NULL, 0, &report),
                     TAIQU_ERR_RANGE);
    assert_int_equal(taiqu_analyze(&cfg, intervals, TAIQU_MAX_INTERVALS + 1, meters, 3, NULL, 0,
                                   &report),
                     TAIQU_ERR_RANGE);
    intervals[0].ia_ma = -1;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, NULL, 0, &report),
                     TAIQU_ERR_RANGE);
    intervals[0].ia_ma = 100000;
    wh[0][0] = TAIQU_MAX_METER_WH + 1;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, NULL, 0, &report),
                     TAIQU_ERR_RANGE);
    wh[0][0] = 400;
    cfg.unbalance_warn_permille = cfg.unbalance_alarm_permille + 1;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 3, NULL, 0, &report),
                     TAIQU_ERR_CONFIG);
}

static void test_cross_midnight_night_window(void **state) {
    (void)state;
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    cfg.night_start_hour = 22; /* 22:00-05:00 crosses midnight */
    cfg.night_end_hour = 5;
    static taiqu_interval_t intervals[N];
    static int32_t wh[1][N];
    taiqu_meter_t meters[1];
    for (int t = 0; t < N; t++) {
        intervals[t].ia_ma = intervals[t].ib_ma = intervals[t].ic_ma = 100000;
        intervals[t].valid = 1;
        int hour = t / 4;
        wh[0][t] = (hour >= 22 || hour < 5) ? 800 : 20;
        intervals[t].user_sum_wh = wh[0][t];
        intervals[t].supply_wh = intervals[t].user_sum_wh * 1000 / 970;
    }
    meters[0].meter_id = 4000;
    meters[0].phase = 0;
    meters[0].active = 1;
    meters[0].wh = wh[0];
    taiqu_anomaly_t anomalies[1];
    taiqu_report_t report;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 1, anomalies, 1, &report),
                     TAIQU_OK);
    /* Night energy 28*800=22400 of 23760 total -> 943 permille. */
    assert_int_equal(anomalies[0].night_share_permille, 943);
    assert_true((anomalies[0].flags & TAIQU_FLAG_NIGHT) == TAIQU_FLAG_NIGHT);

    /* Degenerate / out-of-range windows stay config errors. */
    cfg.night_start_hour = 5;
    cfg.night_end_hour = 5;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 1, NULL, 0, &report),
                     TAIQU_ERR_CONFIG);
    cfg.night_start_hour = 24;
    cfg.night_end_hour = 5;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 1, NULL, 0, &report),
                     TAIQU_ERR_CONFIG);
    cfg.night_start_hour = 22;
    cfg.night_end_hour = 25;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 1, NULL, 0, &report),
                     TAIQU_ERR_CONFIG);
    cfg.night_end_hour = -1;
    assert_int_equal(taiqu_analyze(&cfg, intervals, N, meters, 1, NULL, 0, &report),
                     TAIQU_ERR_CONFIG);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_unbalance_hand_vectors),
        cmocka_unit_test(test_clean_window_ok),
        cmocka_unit_test(test_unbalanced_and_low_load_mask),
        cmocka_unit_test(test_line_loss_residual_and_coverage),
        cmocka_unit_test(test_anomaly_flags_and_topk),
        cmocka_unit_test(test_invalid_inputs_rejected),
        cmocka_unit_test(test_cross_midnight_night_window),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
