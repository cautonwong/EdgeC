/* mfg-oee-vibration-pack hand-checked host test. Every expected value below
 * is derived by hand from the spec (never from the implementation output).
 * Default config: maint_high_rms 5.0, maint_low_rms 1.0,
 * maint_hysteresis_band 1.0 (release = low + band = 2.0), confirm_windows 2,
 * vib_window_size 4, max_abs_sample 1000, max_age_s 60.
 *
 * Build/run:
 *   gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 *       mfg_oee_vibration.c mfg_oee_vibration_test.c -lm
 */
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "mfg_oee_vibration.h"

static int failures;

typedef struct {
    double availability;
    double performance;
    double quality;
    double oee;
    double vib_rms;
    double vib_kurtosis;
    double vib_crest;
    mfg_maint_alarm_t alarm;
    bool valid;
    bool oee_valid;
    bool perf_clamped;
    mfg_reason_t reason;
} want_t;

static bool near_tol(double a, double b, double tol) {
    return fabs(a - b) <= tol;
}

static want_t invalid_want(mfg_reason_t reason) {
    want_t w;
    memset(&w, 0, sizeof(w));
    w.availability = -1.0;
    w.performance = -1.0;
    w.quality = -1.0;
    w.oee = -1.0;
    w.vib_rms = -1.0;
    w.vib_kurtosis = -1.0;
    w.vib_crest = -1.0;
    w.alarm = MFG_MAINT_DATA_INVALID;
    w.valid = false;
    w.oee_valid = false;
    w.perf_clamped = false;
    w.reason = reason;
    return w;
}

static void check_decision(const char *name, mfg_decision_t d, const want_t *w,
                           double tol) {
    int bad = 0;
    if (!near_tol(d.availability, w->availability, tol)) bad = 1;
    if (!near_tol(d.performance, w->performance, tol)) bad = 1;
    if (!near_tol(d.quality, w->quality, tol)) bad = 1;
    if (!near_tol(d.oee, w->oee, tol)) bad = 1;
    if (!near_tol(d.vib_rms, w->vib_rms, tol)) bad = 1;
    if (!near_tol(d.vib_kurtosis, w->vib_kurtosis, tol)) bad = 1;
    if (!near_tol(d.vib_crest_factor, w->vib_crest, tol)) bad = 1;
    if (d.maint_alarm != w->alarm) bad = 1;
    if (d.valid != w->valid) bad = 1;
    if (d.oee_valid != w->oee_valid) bad = 1;
    if (d.performance_clamped != w->perf_clamped) bad = 1;
    if (d.reason != w->reason) bad = 1;
    if (!bad) return;
    fprintf(stderr,
            "FAIL %s: got avail=%.6f perf=%.6f qual=%.6f oee=%.6f rms=%.6f "
            "kurt=%.6f crest=%.6f alarm=%s valid=%d oee_valid=%d "
            "clamped=%d reason=%s; want avail=%.6f perf=%.6f qual=%.6f "
            "oee=%.6f rms=%.6f kurt=%.6f crest=%.6f alarm=%s valid=%d "
            "oee_valid=%d clamped=%d reason=%s\n",
            name, d.availability, d.performance, d.quality, d.oee,
            d.vib_rms, d.vib_kurtosis, d.vib_crest_factor,
            mfg_maint_alarm_name(d.maint_alarm), d.valid ? 1 : 0,
            d.oee_valid ? 1 : 0, d.performance_clamped ? 1 : 0,
            mfg_reason_name(d.reason), w->availability, w->performance,
            w->quality, w->oee, w->vib_rms, w->vib_kurtosis, w->vib_crest,
            mfg_maint_alarm_name(w->alarm), w->valid ? 1 : 0,
            w->oee_valid ? 1 : 0, w->perf_clamped ? 1 : 0,
            mfg_reason_name(w->reason));
    failures++;
}

static mfg_input_t base_input(void) {
    mfg_input_t in;
    memset(&in, 0, sizeof(in));
    in.planned_time_s = 3600.0;
    in.run_time_s = 3000.0;
    in.ideal_cycle_s = 0.8;
    in.total_count = 3000.0;
    in.good_count = 2970.0;
    in.vib_sample = 0.0;
    in.data_age_s = 0.0;
    in.quality_good = true;
    return in;
}

/* Drive n ticks with the same base input and the given sample sequence. */
static mfg_decision_t run_samples(const mfg_config_t *cfg, mfg_state_t *st,
                                  mfg_input_t in, const double *samples,
                                  int n) {
    mfg_decision_t d;
    memset(&d, 0, sizeof(d));
    for (int i = 0; i < n; i++) {
        in.vib_sample = samples[i];
        d = mfg_evaluate(cfg, st, &in);
        *st = d.next_state;
    }
    return d;
}

/* Fresh state + four baseline ±1 samples => window RMS 1, kurtosis -2. */
static mfg_decision_t settled_base(const mfg_config_t *cfg, mfg_state_t *st,
                                   mfg_input_t in) {
    const double samples[4] = {1.0, -1.0, 1.0, -1.0};
    mfg_state_init(st);
    return run_samples(cfg, st, in, samples, 4);
}

static void test_defaults_and_config(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    if (!mfg_config_valid(cfg)) {
        fprintf(stderr, "FAIL default config must be valid\n");
        failures++;
    }
    if (mfg_config_valid(NULL)) {
        fprintf(stderr, "FAIL NULL config must be invalid\n");
        failures++;
    }
    if (strcmp(mfg_maint_alarm_name(MFG_MAINT_ALARM), "alarm") != 0 ||
        strcmp(mfg_maint_alarm_name(MFG_MAINT_DATA_INVALID),
               "data_invalid") != 0 ||
        strcmp(mfg_reason_name(MFG_REASON_ROLLBACK), "counter_rollback") !=
            0) {
        fprintf(stderr, "FAIL symbolic names mismatch\n");
        failures++;
    }
    mfg_state_init(NULL); /* must be a safe no-op */

    mfg_config_t bad = *cfg;
    /* high <= low + band: all three are threshold inversions. */
    bad = *cfg;
    bad.maint_high_rms = 2.0;
    bad.maint_low_rms = 1.0;
    bad.maint_hysteresis_band = 1.0;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL high<=low+band (equal) must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.maint_high_rms = 1.0;
    bad.maint_low_rms = 1.0;
    bad.maint_hysteresis_band = 0.0;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL high<=low must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.maint_low_rms = -0.1;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL negative low threshold must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.maint_hysteresis_band = -1.0;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL negative hysteresis band must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.confirm_windows = 0;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL confirm_windows 0 must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.vib_window_size = 3;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL vib_window_size 3 must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.vib_window_size = MFG_VIB_WINDOW_MAX + 1u;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL vib_window_size 257 must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.max_abs_sample = 0.0;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL max_abs_sample 0 must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.max_age_s = 0.0;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL max_age_s 0 must be rejected\n");
        failures++;
    }
    bad = *cfg;
    bad.maint_high_rms = NAN;
    if (mfg_config_valid(&bad)) {
        fprintf(stderr, "FAIL NaN threshold must be rejected\n");
        failures++;
    }
}

/* Default config, four ±1 samples:
 * availability = 3000/3600 = 5/6 = 0.8333333333
 * performance  = 0.8*3000/3000 = 0.8
 * quality      = 2970/3000 = 0.99
 * oee          = (5/6)*0.8*0.99 = 2/3*0.99 = 0.66
 * window {1,-1,1,-1}: rms = sqrt(4/4)=1; mean 0; m2=1; m4=1;
 * excess kurtosis = m4/m2^2 - 3 = 1 - 3 = -2; crest = 1/1 = 1. */
static void test_oee_normal(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    mfg_state_t st;
    want_t w = {
        .availability = 5.0 / 6.0, .performance = 0.8, .quality = 0.99,
        .oee = 0.66, .vib_rms = 1.0, .vib_kurtosis = -2.0, .vib_crest = 1.0,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = true,
        .perf_clamped = false, .reason = MFG_REASON_OK
    };
    mfg_decision_t d = settled_base(cfg, &st, base_input());
    check_decision("oee-normal", d, &w, 1e-9);
}

/* Performance clamp:
 * P=7200, R=6600 => availability = 6600/7200 = 11/12
 * raw performance = 0.8*9000/6600 = 7200/6600 = 12/11 > 1 -> clamped 1.0
 * quality = 8910/9000 = 0.99
 * oee = (11/12)*1.0*0.99 = 10.89/12 = 0.9075 */
static void test_oee_performance_clamp(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    mfg_state_t st;
    mfg_input_t in = base_input();
    in.planned_time_s = 7200.0;
    in.run_time_s = 6600.0;
    in.total_count = 9000.0;
    in.good_count = 8910.0;
    want_t w = {
        .availability = 11.0 / 12.0, .performance = 1.0, .quality = 0.99,
        .oee = 0.9075, .vib_rms = 1.0, .vib_kurtosis = -2.0, .vib_crest = 1.0,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = true,
        .perf_clamped = true, .reason = MFG_REASON_OK
    };
    mfg_decision_t d = settled_base(cfg, &st, in);
    check_decision("oee-perf-clamp", d, &w, 1e-9);
}

/* Zero denominators => sentinel -1, oee -1, oee_valid false, valid true.
 * P=0,R=0 => availability -1; R=0 => performance -1; total=0 => quality -1. */
static void test_oee_zero_denominators(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    mfg_state_t st;
    mfg_input_t in = base_input();
    in.planned_time_s = 0.0;
    in.run_time_s = 0.0;
    in.ideal_cycle_s = 1.0;
    in.total_count = 0.0;
    in.good_count = 0.0;
    want_t w = {
        .availability = -1.0, .performance = -1.0, .quality = -1.0,
        .oee = -1.0, .vib_rms = 1.0, .vib_kurtosis = -2.0, .vib_crest = 1.0,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = false,
        .perf_clamped = false, .reason = MFG_REASON_OEE_INCOMPLETE
    };
    mfg_decision_t d = settled_base(cfg, &st, in);
    check_decision("oee-zero-denominators", d, &w, 1e-9);

    /* Partial: P=100,R=50 => avail 0.5; ideal 0, total 10 => perf 0;
     * quality 10/10 = 1; oee = 0.5*0*1 = 0, all factors defined. */
    in.planned_time_s = 100.0;
    in.run_time_s = 50.0;
    in.ideal_cycle_s = 0.0;
    in.total_count = 10.0;
    in.good_count = 10.0;
    want_t w2 = {
        .availability = 0.5, .performance = 0.0, .quality = 1.0, .oee = 0.0,
        .vib_rms = 1.0, .vib_kurtosis = -2.0, .vib_crest = 1.0,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = true,
        .perf_clamped = false, .reason = MFG_REASON_OK
    };
    d = settled_base(cfg, &st, in);
    check_decision("oee-partial-sentinel", d, &w2, 1e-9);
}

/* Sine wave x[n] = A*sin(2*pi*n/N), A=2, N=256, one full cycle:
 * continuous-time identities: RMS = A/sqrt(2) = sqrt(2) = 1.41421356,
 * crest factor = peak/RMS = A/(A/sqrt(2)) = sqrt(2),
 * excess kurtosis = -1.5.
 * The 256-point grid hits the crest exactly at n=64 (sin(pi/2)=1), and the
 * quadrature error is far below the stated tolerances (RMS/crest 1e-3,
 * kurtosis 1e-2). */
static void test_vib_sine_analytic(void) {
    mfg_config_t cfg = mfg_default_config;
    cfg.maint_high_rms = 1e6; /* keep alarm quiet */
    cfg.maint_low_rms = 1.0;
    cfg.maint_hysteresis_band = 1.0;
    cfg.confirm_windows = 1;
    cfg.vib_window_size = 256;
    const double pi = 3.14159265358979323846;
    static double samples[256];
    for (int n = 0; n < 256; n++) {
        samples[n] = 2.0 * sin(2.0 * pi * (double)n / 256.0);
    }
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_decision_t d =
        run_samples(&cfg, &st, base_input(), samples, 256);
    want_t w = {
        .availability = 5.0 / 6.0, .performance = 0.8, .quality = 0.99,
        .oee = 0.66, .vib_rms = 1.4142135623730951,
        .vib_kurtosis = -1.5, .vib_crest = 1.4142135623730951,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = true,
        .perf_clamped = false, .reason = MFG_REASON_OK
    };
    /* Tolerance: RMS/crest 1e-3, kurtosis 1e-2 (discrete sampling). */
    check_decision("vib-sine-rms", d, &w, 1e-3);
    if (fabs(d.vib_kurtosis - (-1.5)) > 1e-2) {
        fprintf(stderr, "FAIL vib-sine-kurtosis got %.9f want -1.5 (tol 1e-2)\n",
                d.vib_kurtosis);
        failures++;
    }
}

/* Impulse: N=256 samples, one sample B=100 and 255 zeros.
 * sum = 100; sum sq = 10000.
 * rms = sqrt(10000/256) = 100/16 = 6.25.
 * crest = 100/6.25 = 16.
 * Exact single-spike excess kurtosis for N samples:
 *   mean = B/N; m2 = B^2 (N-1)/N^2;
 *   m4 = B^4 [(N-1)^4 + (N-1)] / N^5;
 *   m4/m2^2 = [(N-1)^3 + 1] / (N (N-1));
 *   excess = (255^3 + 1)/(256*255) - 3 = 16581376/65280 - 3
 *          = 254.00392156862745 - 3 = 251.00392156862745.
 * Tolerance 1e-6 (closed form, double arithmetic). */
static void test_vib_impulse_analytic(void) {
    mfg_config_t cfg = mfg_default_config;
    cfg.maint_high_rms = 1e6;
    cfg.maint_low_rms = 1.0;
    cfg.maint_hysteresis_band = 1.0;
    cfg.confirm_windows = 1;
    cfg.vib_window_size = 256;
    static double samples[256];
    samples[0] = 100.0;
    for (int i = 1; i < 256; i++) samples[i] = 0.0;
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_decision_t d =
        run_samples(&cfg, &st, base_input(), samples, 256);
    want_t w = {
        .availability = 5.0 / 6.0, .performance = 0.8, .quality = 0.99,
        .oee = 0.66, .vib_rms = 6.25, .vib_kurtosis = 251.00392156862745,
        .vib_crest = 16.0, .alarm = MFG_MAINT_NORMAL, .valid = true,
        .oee_valid = true, .perf_clamped = false, .reason = MFG_REASON_OK
    };
    check_decision("vib-impulse", d, &w, 1e-6);
}

/* Constant window {1,1,1,1}: RMS = 1, crest = 1, variance 0 so excess
 * kurtosis is mathematically undefined -> sentinel -1, still valid. */
static void test_vib_constant_window(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    const double samples[4] = {1.0, 1.0, 1.0, 1.0};
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_decision_t d =
        run_samples(cfg, &st, base_input(), samples, 4);
    want_t w = {
        .availability = 5.0 / 6.0, .performance = 0.8, .quality = 0.99,
        .oee = 0.66, .vib_rms = 1.0, .vib_kurtosis = -1.0, .vib_crest = 1.0,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = true,
        .perf_clamped = false, .reason = MFG_REASON_OK
    };
    check_decision("vib-constant", d, &w, 1e-9);
}

/* Alarm hysteresis / debounce timeline with default config (high 5,
 * low 1, band 1 => release 2, confirm 2, window 4):
 * samples: 1,-1,1,-1, 8,8,1,1,1,1,1
 *  t1..t3: < 4 samples -> vib_warmup fail-closed (window fills).
 *  t4 {-1,1,-1,1}: rms = 1 -> normal (kurt -2, crest 1).
 *  t5 {-1,1,-1,8}: sumsq = 1+1+1+64 = 67; rms = sqrt(67/4) = 4.092676.
 *     4.092676 < 5 -> normal, enter count resets 0.
 *     mean = (-1+1-1+8)/4 = 1.75; deviations -2.75, -0.75, -2.75, 6.25;
 *     m2 = (7.5625+0.5625+7.5625+39.0625)/4 = 54.75/4 = 13.6875;
 *     sum d^4 = 57.19140625*2 + 0.31640625 + 1525.87890625 = 1640.578125;
 *     m4 = 410.14453125; m4/m2^2 - 3 = 410.14453125/187.34765625 - 3
 *         = -0.81078376; crest = 8/sqrt(16.75) = 1.95471111.
 *  t6 {1,-1,8,8}: sumsq = 130; rms = sqrt(32.5) = 5.700877 >= 5 ->
 *     enter count 1 of 2 -> normal. mean = 4; deviations -3,-5,4,4;
 *     m2 = (9+25+16+16)/4 = 16.5; sum d^4 = 81+625+256+256 = 1218;
 *     m4 = 304.5; excess = 304.5/272.25 - 3 = -1.88154270;
 *     crest = 8/5.700877 = 1.40329283.
 *  t7 {-1,8,8,1}: same multiset as t6 -> rms 5.700877 -> enter count 2 ->
 *     ALARM.
 *  t8 {8,8,1,1}: same -> alarm stays.
 *  t9 {8,1,1,1}: sumsq = 67 -> rms 4.092676, in hysteresis band (2,5):
 *     > release 2 so exit count stays 0, alarm stays.
 *  t10 {1,1,1,1}: rms 1 <= release 2 -> exit count 1 of 2 -> alarm stays.
 *     variance 0 -> kurtosis -1 sentinel; crest 1.
 *  t11 {1,1,1,1}: exit count 2 -> NORMAL. */
static void test_alarm_hysteresis_timeline(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    const double samples[11] = {1.0, -1.0, 1.0, -1.0, 8.0, 8.0,
                                1.0, 1.0,  1.0, 1.0,  1.0};
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_input_t in = base_input();
    want_t w_invalid = invalid_want(MFG_REASON_VIB_WARMUP);
    want_t w_normal_base = {
        .availability = 5.0 / 6.0, .performance = 0.8, .quality = 0.99,
        .oee = 0.66, .vib_rms = 1.0, .vib_kurtosis = -2.0, .vib_crest = 1.0,
        .alarm = MFG_MAINT_NORMAL, .valid = true, .oee_valid = true,
        .perf_clamped = false, .reason = MFG_REASON_OK
    };
    want_t w_alarm = w_normal_base;
    want_t w_t5 = w_normal_base;
    want_t w_t6 = w_normal_base;
    want_t w_t9 = w_normal_base;
    want_t w_t10 = w_normal_base;

    want_t expect[11];
    for (int i = 0; i < 11; i++) expect[i] = w_normal_base;
    for (int i = 0; i < 3; i++) expect[i] = w_invalid;
    expect[4] = w_t5;
    expect[4].vib_rms = sqrt(67.0 / 4.0);
    expect[4].vib_kurtosis = -0.8107837618064679;
    expect[4].vib_crest = 8.0 / sqrt(67.0 / 4.0);
    expect[5] = w_t6;
    expect[5].vib_rms = sqrt(130.0 / 4.0);
    expect[5].vib_kurtosis = -1.881542699724518;
    expect[5].vib_crest = 8.0 / sqrt(130.0 / 4.0);
    expect[6] = expect[5];
    expect[6].alarm = MFG_MAINT_ALARM;
    expect[7] = expect[5];
    expect[7].alarm = MFG_MAINT_ALARM;
    expect[7].vib_kurtosis = -2.0;
    expect[8] = w_t9;
    expect[8].alarm = MFG_MAINT_ALARM;
    expect[8].vib_rms = sqrt(67.0 / 4.0);
    expect[8].vib_kurtosis = -0.6666666666666666;
    expect[8].vib_crest = 8.0 / sqrt(67.0 / 4.0);
    expect[9] = w_t10;
    expect[9].alarm = MFG_MAINT_ALARM;
    expect[9].vib_kurtosis = -1.0;
    expect[10] = w_t10;
    expect[10].vib_kurtosis = -1.0;
    (void)w_alarm;

    for (int i = 0; i < 11; i++) {
        in.vib_sample = samples[i];
        mfg_decision_t d = mfg_evaluate(cfg, &st, &in);
        st = d.next_state;
        char name[48];
        snprintf(name, sizeof(name), "alarm-timeline-t%d", i + 1);
        check_decision(name, d, &expect[i], 1e-6);
    }
}

/* Interruption resets the debounce counter. Config high 5, low 1, band 1,
 * confirm_windows 4, window 4. Samples (14 ticks):
 *   1,-1,1,-1, 8,8,1,1,1, 8,8,8,8,8
 *  t1..t3: < 4 samples -> data_invalid (window fills).
 *  t4 {1,-1,1,-1}: rms 1, enter 0.
 *  t5 {-1,1,-1,8}: rms sqrt(67/4)=4.09 < 5 -> enter 0.
 *  t6 {1,-1,8,8}: rms sqrt(130/4)=5.70 -> enter 1.
 *  t7 {-1,8,8,1}: rms 5.70 -> enter 2.
 *  t8 {8,8,1,1}: rms 5.70 -> enter 3 (< 4, still normal).
 *  t9 {8,1,1,1}: rms sqrt(67/4)=4.09 < 5 -> run interrupted, enter 0.
 *  t10 {1,1,1,8}: rms 4.09 -> enter 0.
 *  t11 {1,1,8,8}: rms 5.70 -> enter 1.
 *  t12 {1,8,8,8}: sumsq 193/4 -> rms 6.95 -> enter 2.
 *  t13 {8,8,8,8}: rms 8 -> enter 3 (< 4).
 *  t14 {8,8,8,8}: rms 8 -> enter 4 -> ALARM. */
static void test_alarm_debounce_interrupted(void) {
    mfg_config_t cfg = mfg_default_config;
    cfg.confirm_windows = 4;
    cfg.vib_window_size = 4;
    const double seq[14] = {
        1.0, -1.0, 1.0, -1.0, 8.0, 8.0, 1.0, 1.0, 1.0,
        8.0, 8.0, 8.0, 8.0, 8.0
    };
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_input_t in = base_input();
    mfg_maint_alarm_t got[14];
    for (int i = 0; i < 14; i++) {
        in.vib_sample = seq[i];
        mfg_decision_t d = mfg_evaluate(&cfg, &st, &in);
        got[i] = d.maint_alarm;
        st = d.next_state;
    }
    for (int i = 0; i < 3; i++) {
        if (got[i] != MFG_MAINT_DATA_INVALID) {
            fprintf(stderr,
                    "FAIL debounce-interrupted t%d: want data_invalid got %s\n",
                    i + 1, mfg_maint_alarm_name(got[i]));
            failures++;
        }
    }
    for (int i = 3; i < 13; i++) {
        if (got[i] != MFG_MAINT_NORMAL) {
            fprintf(stderr,
                    "FAIL debounce-interrupted t%d: want normal got %s\n",
                    i + 1, mfg_maint_alarm_name(got[i]));
            failures++;
        }
    }
    if (got[13] != MFG_MAINT_ALARM) {
        fprintf(stderr,
                "FAIL debounce-interrupted t14: want alarm got %s\n",
                mfg_maint_alarm_name(got[13]));
        failures++;
    }
}

/* Fail-closed while alarm active preserves alarm state and window, and
 * does not clear the alarm. */
static void test_fail_closed_preserves_alarm(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_input_t in = base_input();
    const double seq[7] = {1.0, -1.0, 1.0, -1.0, 8.0, 8.0, 1.0};
    mfg_decision_t d;
    for (int i = 0; i < 7; i++) {
        in.vib_sample = seq[i];
        d = mfg_evaluate(cfg, &st, &in);
        st = d.next_state;
    }
    if (d.maint_alarm != MFG_MAINT_ALARM || !st.alarm_active) {
        fprintf(stderr, "FAIL fail-closed-preserve setup did not alarm\n");
        failures++;
        return;
    }
    mfg_state_t before = st;

    /* Bad quality: alarm state, pending counts, window and counters all
     * preserved; output is DATA_INVALID with -1 sentinels. */
    mfg_input_t bad = in;
    bad.quality_good = false;
    bad.vib_sample = 0.5;
    bad.planned_time_s = 9999.0;
    want_t w = invalid_want(MFG_REASON_QUALITY);
    d = mfg_evaluate(cfg, &st, &bad);
    check_decision("fail-closed-preserve-quality", d, &w, 1e-9);
    if (!d.next_state.alarm_active || d.next_state.enter_count != before.enter_count ||
        d.next_state.exit_count != before.exit_count ||
        d.next_state.count != before.count ||
        d.next_state.head != before.head ||
        d.next_state.last_planned_time_s != before.last_planned_time_s ||
        memcmp(d.next_state.samples, before.samples, sizeof(before.samples)) != 0) {
        fprintf(stderr, "FAIL fail-closed-preserve state mutated\n");
        failures++;
    }

    /* Stale age also preserves. */
    mfg_input_t stale = in;
    stale.data_age_s = 60.1;
    w = invalid_want(MFG_REASON_STALE);
    d = mfg_evaluate(cfg, &st, &stale);
    check_decision("fail-closed-preserve-stale", d, &w, 1e-9);
    if (!d.next_state.alarm_active) {
        fprintf(stderr, "FAIL stale cleared alarm\n");
        failures++;
    }

    /* Continue from the preserved state with a low sample: still alarm
     * until two low windows confirm exit. */
    in.vib_sample = 1.0;
    st = d.next_state;
    d = mfg_evaluate(cfg, &st, &in); /* window {8,8,1,1} rms 5.70 */
    if (d.maint_alarm != MFG_MAINT_ALARM) {
        fprintf(stderr, "FAIL preserved alarm did not stay active\n");
        failures++;
    }
    st = d.next_state;
    in.vib_sample = 1.0;
    d = mfg_evaluate(cfg, &st, &in); /* {8,1,1,1} rms 4.09 > release 2 */
    if (d.maint_alarm != MFG_MAINT_ALARM) {
        fprintf(stderr, "FAIL hysteresis band cleared alarm\n");
        failures++;
    }
    st = d.next_state;
    in.vib_sample = 1.0;
    d = mfg_evaluate(cfg, &st, &in); /* {1,1,1,1} exit count 1 */
    if (d.maint_alarm != MFG_MAINT_ALARM) {
        fprintf(stderr, "FAIL single low window cleared alarm\n");
        failures++;
    }
    st = d.next_state;
    in.vib_sample = 1.0;
    d = mfg_evaluate(cfg, &st, &in); /* exit count 2 -> normal */
    if (d.maint_alarm != MFG_MAINT_NORMAL) {
        fprintf(stderr, "FAIL two low windows did not clear alarm\n");
        failures++;
    }
}

/* Dirty data / NaN sample: rejected without polluting the ring window. */
static void test_dirty_data_and_window_integrity(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    mfg_input_t in = base_input();
    const double base[4] = {1.0, -1.0, 1.0, -1.0};

    mfg_state_t clean;
    mfg_state_init(&clean);
    mfg_decision_t dc = run_samples(cfg, &clean, in, base, 4);

    mfg_state_t dirty = clean;
    mfg_input_t bad = in;
    bad.vib_sample = NAN;
    mfg_decision_t d = mfg_evaluate(cfg, &dirty, &bad);
    want_t w = invalid_want(MFG_REASON_RANGE);
    check_decision("dirty-nan-sample", d, &w, 1e-9);

    /* Apply a further valid sample 2.0 to both states: last window is
     * {-1,1,-1,2}: sumsq 7 -> rms sqrt(7/4)=1.3228756555, crest
     * 2/sqrt(7/4)=1.5118578920; mean 0.25, m2=1.6875, m4=3.64453125 ->
     * excess kurtosis 3.64453125/2.84765625 - 3 = -1.7201646091.
     * Identical clean/dirty decisions prove the NaN sample did not enter
     * the ring. */
    mfg_input_t next = in;
    next.vib_sample = 2.0;
    mfg_decision_t d_clean = mfg_evaluate(cfg, &clean, &next);
    mfg_decision_t d_after = mfg_evaluate(cfg, &dirty, &next);
    want_t wn = {
        .availability = 5.0 / 6.0, .performance = 0.8, .quality = 0.99,
        .oee = 0.66, .vib_rms = 1.3228756555322954,
        .vib_kurtosis = -1.7201646090534979,
        .vib_crest = 1.5118578920369088, .alarm = MFG_MAINT_NORMAL,
        .valid = true, .oee_valid = true, .perf_clamped = false,
        .reason = MFG_REASON_OK
    };
    check_decision("window-not-polluted", d_after, &wn, 1e-9);
    if (memcmp(&d_clean, &d_after, sizeof(d_clean)) != 0) {
        fprintf(stderr, "FAIL NaN polluted ring window (differs from clean)\n");
        failures++;
    }
    (void)dc;

    /* Other dirty/range inputs. */
    struct {
        const char *name;
        mfg_reason_t reason;
        int kind;
        double value;
    } cases[] = {
        {"inf-sample", MFG_REASON_RANGE, 0, INFINITY},
        {"sample-over-bound", MFG_REASON_RANGE, 0, 1001.0},
        {"planned-negative", MFG_REASON_RANGE, 1, -1.0},
        {"run-negative", MFG_REASON_RANGE, 2, -1.0},
        {"ideal-negative", MFG_REASON_RANGE, 3, -1.0},
        {"total-negative", MFG_REASON_RANGE, 4, -1.0},
        {"good-negative", MFG_REASON_RANGE, 5, -1.0},
        {"run-gt-planned", MFG_REASON_RANGE, 6, 3601.0},
        {"good-gt-total", MFG_REASON_RANGE, 7, 3001.0},
        {"age-negative", MFG_REASON_RANGE, 8, -1.0},
        {"nan-planned", MFG_REASON_RANGE, 1, NAN},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        mfg_state_t st;
        settled_base(cfg, &st, in);
        mfg_input_t x = in;
        switch (cases[i].kind) {
        case 0: x.vib_sample = cases[i].value; break;
        case 1: x.planned_time_s = cases[i].value; break;
        case 2: x.run_time_s = cases[i].value; break;
        case 3: x.ideal_cycle_s = cases[i].value; break;
        case 4: x.total_count = cases[i].value; break;
        case 5: x.good_count = cases[i].value; break;
        case 6: x.run_time_s = cases[i].value; break;
        case 7: x.good_count = cases[i].value; break;
        case 8: x.data_age_s = cases[i].value; break;
        }
        want_t wc = invalid_want(cases[i].reason);
        d = mfg_evaluate(cfg, &st, &x);
        check_decision(cases[i].name, d, &wc, 1e-9);
    }

    /* Counter rollback: planned time goes backwards vs. committed state. */
    mfg_state_t st;
    settled_base(cfg, &st, in);
    mfg_input_t back = in;
    back.planned_time_s = 3599.0;
    d = mfg_evaluate(cfg, &st, &back);
    w = invalid_want(MFG_REASON_ROLLBACK);
    check_decision("counter-rollback-planned", d, &w, 1e-9);
    back = in;
    back.total_count = 2999.0;
    back.good_count = 2969.0;
    d = mfg_evaluate(cfg, &st, &back);
    check_decision("counter-rollback-total", d, &w, 1e-9);

    /* Warmup: < 4 samples fails closed but advances the ring. */
    mfg_state_t warm;
    mfg_state_init(&warm);
    mfg_input_t first = in;
    first.vib_sample = 1.0;
    d = mfg_evaluate(cfg, &warm, &first);
    want_t ww = invalid_want(MFG_REASON_VIB_WARMUP);
    check_decision("vib-warmup-first", d, &ww, 1e-9);
    if (d.next_state.count != 1) {
        fprintf(stderr, "FAIL warmup did not fill ring (count %u)\n",
                d.next_state.count);
        failures++;
    }

    /* All-zero window: zero RMS -> fail closed. */
    mfg_state_t zero;
    mfg_state_init(&zero);
    const double zeros[4] = {0.0, 0.0, 0.0, 0.0};
    d = run_samples(cfg, &zero, in, zeros, 4);
    check_decision("vib-zero-window", d, &ww, 1e-9);
}

/* NULL / uninitialised state / invalid config fail closed. */
static void test_arg_and_uninit_guard(void) {
    const mfg_config_t *cfg = &mfg_default_config;
    mfg_input_t in = base_input();
    mfg_state_t st;
    mfg_state_init(&st);
    mfg_decision_t d;

    want_t w_cfg = invalid_want(MFG_REASON_CONFIG);
    d = mfg_evaluate(NULL, &st, &in);
    check_decision("null-config", d, &w_cfg, 1e-9);
    /* Valid state is preserved on a config error so the caller can fix
     * the config and continue (same fail-closed convention as marine). */
    if (!mfg_state_valid(&d.next_state) ||
        memcmp(&d.next_state, &st, sizeof(st)) != 0) {
        fprintf(stderr, "FAIL null-config did not preserve valid state\n");
        failures++;
    }

    mfg_config_t bad = *cfg;
    bad.maint_high_rms = 2.0;
    bad.maint_low_rms = 1.0;
    bad.maint_hysteresis_band = 1.0;
    d = mfg_evaluate(&bad, &st, &in);
    check_decision("inverted-config", d, &w_cfg, 1e-9);

    want_t w_arg = invalid_want(MFG_REASON_ARG);
    d = mfg_evaluate(cfg, NULL, &in);
    check_decision("null-state", d, &w_arg, 1e-9);
    d = mfg_evaluate(cfg, &st, NULL);
    check_decision("null-input", d, &w_arg, 1e-9);
    if (d.next_state.magic != st.magic) {
        fprintf(stderr, "FAIL null-input did not preserve state\n");
        failures++;
    }

    mfg_state_t uninit;
    memset(&uninit, 0, sizeof(uninit));
    d = mfg_evaluate(cfg, &uninit, &in);
    check_decision("uninit-zero-state", d, &w_arg, 1e-9);
    memset(&uninit, 0xA5, sizeof(uninit));
    d = mfg_evaluate(cfg, &uninit, &in);
    check_decision("uninit-garbage-state", d, &w_arg, 1e-9);

    /* Tampered initialised state (bad count / NaN sample slot). */
    mfg_state_t tampered;
    mfg_state_init(&tampered);
    tampered.count = MFG_VIB_WINDOW_MAX + 1u;
    d = mfg_evaluate(cfg, &tampered, &in);
    check_decision("state-bad-count", d, &w_arg, 1e-9);
    mfg_state_init(&tampered);
    tampered.samples[3] = NAN;
    d = mfg_evaluate(cfg, &tampered, &in);
    check_decision("state-nan-sample", d, &w_arg, 1e-9);
}

int main(void) {
    test_defaults_and_config();
    test_oee_normal();
    test_oee_performance_clamp();
    test_oee_zero_denominators();
    test_vib_sine_analytic();
    test_vib_impulse_analytic();
    test_vib_constant_window();
    test_alarm_hysteresis_timeline();
    test_alarm_debounce_interrupted();
    test_fail_closed_preserves_alarm();
    test_dirty_data_and_window_integrity();
    test_arg_and_uninit_guard();
    if (failures) {
        fprintf(stderr, "%d test failure(s)\n", failures);
        return 1;
    }
    printf("mfg_oee_vibration_test: all hand-checked cases passed\n");
    return 0;
}
