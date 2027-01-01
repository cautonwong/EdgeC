/* waveform-pq host test (gcc-run, no SDK, no heap).
 *
 * Synthetic hand-computed checks for the pure core:
 *   harmonics/THD, frequency offsets, fundamental phase, three-phase
 *   unbalance, IEEE 1159 events + fault capture, negative cases (DC, noise,
 *   dropped samples, square wave, zero input, NaN/Inf) and a 100-window
 *   timing benchmark.
 *
 * Conventions (see waveform_pq.h):
 *   phase is relative to window start, cosine convention:
 *   x[n] = A_rms * sqrt(2) * cos(2*pi*f*n/fs + phi).
 *   THD% = 100 * sqrt(sum_{h=2..50} mag_h^2) / mag_1.
 */
#define _POSIX_C_SOURCE 199309L

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "waveform_pq.h"

#define TEST_PI 3.14159265358979323846
#define TEST_SQRT2 1.41421356237309504880
#define TEST_SQRT3 1.73205080756887729353

static wpq_state_t g_state;
static wpq_features_t g_feat;
static wpq_event_t g_events[8];
static int g_event_count;
static uint64_t g_seq;
static int g_failures;

static void expect_true(const char *name, int ok) {
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        g_failures++;
    }
}

static void expect_near(const char *name, double got, double want, double tol) {
    if (!(fabs(got - want) <= tol)) {
        fprintf(stderr, "FAIL %s: got %.6f want %.6f tol %.6f\n", name, got,
                want, tol);
        g_failures++;
    }
}

static void expect_rel(const char *name, double got, double want, double rel) {
    double tol = fabs(want) * rel;
    if (tol < 1e-9) tol = 1e-9;
    if (!(fabs(got - want) <= tol)) {
        fprintf(stderr, "FAIL %s: got %.6f want %.6f (%.3f%% tol)\n", name,
                got, want, rel * 100.0);
        g_failures++;
    }
}

static double deg2rad(double deg) { return deg * TEST_PI / 180.0; }

static void begin_test(void) {
    wpq_init(&g_state, &wpq_default_config);
    memset(&g_feat, 0, sizeof(g_feat));
    g_event_count = 0;
    g_seq = 0;
}

/* ---------------------------------------------------------------------- */
/* synthetic signal generator                                              */
/* ---------------------------------------------------------------------- */

typedef void (*gen_fn)(void *ctx, int n, const wpq_config_t *cfg, float out[6]);

typedef struct {
    double f0;
    double amp[6];
    double phase_deg[6];
    double dc[6];
    int n_harm[6];
    int harm_order[6][2];
    double harm_pct[6][2];
    double harm_phase_deg[6][2];
    double noise_rms; /* added to channel 0 only, deterministic uniform */
    uint32_t rng;
} sig_t;

static void sig_balanced(sig_t *s, double f0) {
    memset(s, 0, sizeof(*s));
    s->f0 = f0;
    s->amp[WPQ_CH_VA] = 220.0;
    s->amp[WPQ_CH_VB] = 220.0;
    s->amp[WPQ_CH_VC] = 220.0;
    s->phase_deg[WPQ_CH_VA] = 0.0;
    s->phase_deg[WPQ_CH_VB] = -120.0;
    s->phase_deg[WPQ_CH_VC] = 120.0;
    s->amp[WPQ_CH_IA] = 5.0;
    s->amp[WPQ_CH_IB] = 5.0;
    s->amp[WPQ_CH_IC] = 5.0;
    s->phase_deg[WPQ_CH_IA] = 0.0;
    s->phase_deg[WPQ_CH_IB] = -120.0;
    s->phase_deg[WPQ_CH_IC] = 120.0;
    s->rng = 0x12345678u;
}

static void gen_sig(void *ctx, int n, const wpq_config_t *cfg, float out[6]) {
    sig_t *s = (sig_t *)ctx;
    double t = (double)n / cfg->fs;
    for (int ch = 0; ch < 6; ch++) {
        double ph = deg2rad(s->phase_deg[ch]);
        double v = s->amp[ch] * TEST_SQRT2 * cos(2.0 * TEST_PI * s->f0 * t + ph);
        for (int h = 0; h < s->n_harm[ch]; h++) {
            double hp = deg2rad(s->harm_phase_deg[ch][h]);
            v += s->amp[ch] * (s->harm_pct[ch][h] / 100.0) * TEST_SQRT2 *
                 cos(2.0 * TEST_PI * (double)s->harm_order[ch][h] * s->f0 * t +
                     hp);
        }
        v += s->dc[ch];
        if (ch == 0 && s->noise_rms > 0.0) {
            s->rng = s->rng * 1664525u + 1013904223u;
            double u = (double)(s->rng >> 8) / 16777216.0 * 2.0 - 1.0;
            /* uniform [-1,1] has RMS 1/sqrt(3) */
            v += u * s->noise_rms * TEST_SQRT3;
        }
        out[ch] = (float)v;
    }
}

typedef struct {
    int seg_count;
    struct {
        int frames;
        double va;
        double vb;
        double vc;
    } seg[4];
} event_sig_t;

static void gen_event_signal(void *ctx, int n, const wpq_config_t *cfg,
                             float out[6]) {
    event_sig_t *e = (event_sig_t *)ctx;
    double va = 1.0;
    double vb = 1.0;
    double vc = 1.0;
    int rem = n;
    for (int i = 0; i < e->seg_count; i++) {
        if (rem < e->seg[i].frames) {
            va = e->seg[i].va;
            vb = e->seg[i].vb;
            vc = e->seg[i].vc;
            break;
        }
        rem -= e->seg[i].frames;
    }
    double t = (double)n / cfg->fs;
    double w = 2.0 * TEST_PI * 50.0 * t;
    out[WPQ_CH_VA] = (float)(va * 220.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_VB] =
        (float)(vb * 220.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_VC] =
        (float)(vc * 220.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IA] = (float)(5.0 * TEST_SQRT2 * cos(w));
    out[WPQ_CH_IB] =
        (float)(5.0 * TEST_SQRT2 * cos(w - 2.0 * TEST_PI / 3.0));
    out[WPQ_CH_IC] =
        (float)(5.0 * TEST_SQRT2 * cos(w + 2.0 * TEST_PI / 3.0));
}

static int push_generic(wpq_state_t *st, gen_fn fn, void *ctx, int frames,
                        bool collect_events, wpq_features_t *last_out) {
    int last_window_valid = 0;
    for (int n = 0; n < frames; n++) {
        float samples[6];
        fn(ctx, n, &st->cfg, samples);
        g_seq++;
        wpq_event_t ev;
        memset(&ev, 0, sizeof(ev));
        int rc = wpq_push(st, g_seq, samples, &g_feat, &ev);
        if (rc == WPQ_PUSH_REJECTED) {
            fprintf(stderr, "FAIL unexpected rejected frame at n=%d\n", n);
            g_failures++;
            continue;
        }
        if (collect_events && (rc & WPQ_PUSH_EVENT)) {
            if (g_event_count < 8) g_events[g_event_count++] = ev;
        }
        if (rc & WPQ_PUSH_WINDOW) {
            last_window_valid = g_feat.valid ? 1 : -1;
            if (last_out) *last_out = g_feat;
        }
    }
    return last_window_valid;
}

/* ---------------------------------------------------------------------- */
/* individual checks                                                       */
/* ---------------------------------------------------------------------- */

static double expected_thd_pair(void) {
    /* THD of a fundamental plus 5th 10% and 7th 5%. */
    return 100.0 * sqrt(0.10 * 0.10 + 0.05 * 0.05);
}

static void test_harmonics(void) {
    printf("-- harmonics/THD --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.phase_deg[WPQ_CH_VA] = 30.0;
    sig.phase_deg[WPQ_CH_VB] = -90.0;
    sig.phase_deg[WPQ_CH_VC] = 150.0;
    sig.n_harm[WPQ_CH_VA] = 2;
    sig.harm_order[WPQ_CH_VA][0] = 5;
    sig.harm_pct[WPQ_CH_VA][0] = 10.0;
    sig.harm_phase_deg[WPQ_CH_VA][0] = 20.0;
    sig.harm_order[WPQ_CH_VA][1] = 7;
    sig.harm_pct[WPQ_CH_VA][1] = 5.0;
    sig.harm_phase_deg[WPQ_CH_VA][1] = -30.0;
    sig.n_harm[WPQ_CH_IA] = 1;
    sig.harm_order[WPQ_CH_IA][0] = 3;
    sig.harm_pct[WPQ_CH_IA][0] = 20.0;
    sig.harm_phase_deg[WPQ_CH_IA][0] = 15.0;

    int valid = push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    expect_true("harmonics window valid", valid == 1);
    wpq_features_t f = g_feat;
    expect_true("harmonics f1 valid", f.f1_valid);
    expect_near("harmonics f1", f.f1_hz, 50.0, 0.05);
    expect_true("harmonics quality ok", f.quality_flags == WPQ_QUALITY_OK);

    double want_thd = expected_thd_pair();
    double thd_v = f.ch[WPQ_CH_VA].thd_pct;
    expect_near("THD_V", thd_v, want_thd, 0.2);
    expect_rel("Va 5th mag", f.ch[WPQ_CH_VA].harm_mag_rms[5], 22.0, 0.02);
    expect_rel("Va 7th mag", f.ch[WPQ_CH_VA].harm_mag_rms[7], 11.0, 0.02);
    expect_near("Va 5th pct", f.ch[WPQ_CH_VA].harm_pct[5], 10.0, 0.2);
    expect_near("Va 7th pct", f.ch[WPQ_CH_VA].harm_pct[7], 5.0, 0.2);
    expect_rel("Va fundamental mag", f.ch[WPQ_CH_VA].fund_mag_rms, 220.0, 0.01);
    expect_near("Va fundamental phase", f.ch[WPQ_CH_VA].fund_phase_deg, 30.0,
                2.0);
    expect_near("Va 5th phase", f.ch[WPQ_CH_VA].harm_phase_deg[5], 20.0, 2.0);

    /* Current channel: 3rd harmonic 20% -> THD_I = 20%. */
    expect_near("THD_I", f.ch[WPQ_CH_IA].thd_pct, 20.0, 0.2);
    expect_rel("Ia 3rd mag", f.ch[WPQ_CH_IA].harm_mag_rms[3], 1.0, 0.02);
    expect_rel("Ia fundamental mag", f.ch[WPQ_CH_IA].fund_mag_rms, 5.0, 0.01);

    /* Clean phases stay clean and balanced fundamentals give ~0 unbalance. */
    expect_near("Vb THD", f.ch[WPQ_CH_VB].thd_pct, 0.0, 0.2);
    expect_near("Vc THD", f.ch[WPQ_CH_VC].thd_pct, 0.0, 0.2);
    expect_near("unbalance_v balanced", f.unbalance_v_pct, 0.0, 0.1);
    expect_near("zero_seq_v balanced", f.zero_seq_v_pct, 0.0, 0.1);
    expect_near("unbalance_i balanced", f.unbalance_i_pct, 0.0, 0.1);

    char summary[160];
    size_t n = wpq_format_summary(&f, summary, sizeof(summary));
    expect_true("summary length", n > 0 && n < sizeof(summary));
    expect_true("summary f1 text",
                strstr(summary, "f1=") != NULL && strstr(summary, "Hz") != NULL);
    expect_true("summary thd text", strstr(summary, "thd_v=11.2%") != NULL);

    printf("evidence harmonics: THD_V=%.4f%% (expect %.4f%%) 5th=%.3fV/%.2f%% "
           "7th=%.3fV/%.2f%% THD_I=%.4f%% (expect 20.0000%%) f1=%.4fHz "
           "phase=%.3fdeg unbal_v=%.4f%%\n",
           thd_v, want_thd, f.ch[WPQ_CH_VA].harm_mag_rms[5],
           f.ch[WPQ_CH_VA].harm_pct[5], f.ch[WPQ_CH_VA].harm_mag_rms[7],
           f.ch[WPQ_CH_VA].harm_pct[7], f.ch[WPQ_CH_IA].thd_pct, f.f1_hz,
           f.ch[WPQ_CH_VA].fund_phase_deg, f.unbalance_v_pct);
}

static void test_frequency_offset(void) {
    printf("-- frequency offset --\n");
    const double freqs[2] = {49.2, 50.8};
    double want_thd = expected_thd_pair();
    for (int i = 0; i < 2; i++) {
        begin_test();
        sig_t sig;
        sig_balanced(&sig, freqs[i]);
        sig.n_harm[WPQ_CH_VA] = 2;
        sig.harm_order[WPQ_CH_VA][0] = 5;
        sig.harm_pct[WPQ_CH_VA][0] = 10.0;
        sig.harm_phase_deg[WPQ_CH_VA][0] = 10.0;
        sig.harm_order[WPQ_CH_VA][1] = 7;
        sig.harm_pct[WPQ_CH_VA][1] = 5.0;
        sig.harm_phase_deg[WPQ_CH_VA][1] = -15.0;
        int valid = push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
        expect_true("offset window valid", valid == 1);
        wpq_features_t f = g_feat;
        expect_near("offset f1 error", f.f1_hz, freqs[i], 0.05);
        expect_rel("offset fund mag", f.ch[WPQ_CH_VA].fund_mag_rms, 220.0, 0.01);
        expect_near("offset THD", f.ch[WPQ_CH_VA].thd_pct, want_thd, 0.3);
        printf("evidence offset f0=%.1fHz: f1=%.4fHz (err %.4f) "
               "fund=%.3fV THD=%.4f%%\n",
               freqs[i], f.f1_hz, fabs(f.f1_hz - freqs[i]),
               f.ch[WPQ_CH_VA].fund_mag_rms, f.ch[WPQ_CH_VA].thd_pct);
    }
}

static void test_phase(void) {
    printf("-- fundamental phase --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.phase_deg[WPQ_CH_VA] = 30.0;
    (void)push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    wpq_features_t f = g_feat;
    expect_near("phase 30deg", f.ch[WPQ_CH_VA].fund_phase_deg, 30.0, 2.0);
    printf("evidence phase: Va=%.3fdeg (expect 30.000)\n",
           f.ch[WPQ_CH_VA].fund_phase_deg);
}

static void test_unbalance(void) {
    printf("-- three-phase unbalance --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    (void)push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    wpq_features_t bal = g_feat;
    expect_near("balanced unbalance_v", bal.unbalance_v_pct, 0.0, 0.1);
    expect_near("balanced zero_seq_v", bal.zero_seq_v_pct, 0.0, 0.1);
    expect_near("balanced unbalance_i", bal.unbalance_i_pct, 0.0, 0.1);
    printf("evidence balanced: V1=%.3fV unbal_v=%.4f%% zero_seq_v=%.4f%% "
           "unbal_i=%.4f%%\n",
           bal.seq_v1_rms, bal.unbalance_v_pct, bal.zero_seq_v_pct,
           bal.unbalance_i_pct);

    /* Single-phase amplitude 0.8 pu, phases 0 / -120 / +120.
     * Hand calculation with a = e^j120 (Za = 0.8, Zb = a^2, Zc = a):
     *   V1 = (Za + a*Zb + a^2*Zc)/3 = (0.8 + 1 + 1)/3 = 2.8/3 = 0.933333
     *   V2 = (Za + a^2*Zb + a*Zc)/3 = (0.8 + a + a^2)/3 = (0.8 - 1)/3
     *        = -0.066667
     *   V0 = (Za + Zb + Zc)/3 = (0.8 + a^2 + a)/3 = (0.8 - 1)/3 = -0.066667
     *   |V2|/|V1| = |V0|/|V1| = 0.066667 / 0.933333 = 1/14 = 7.142857 %
     *   |V1| = 0.933333 * 220 V = 205.333 V. */
    begin_test();
    sig_balanced(&sig, 50.0);
    sig.amp[WPQ_CH_VA] = 0.8 * 220.0;
    (void)push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    wpq_features_t unb = g_feat;
    expect_near("unbalance 0.8 amplitude", unb.unbalance_v_pct, 1.0 / 14.0 * 100.0,
                0.2);
    expect_near("zero_seq 0.8 amplitude", unb.zero_seq_v_pct, 1.0 / 14.0 * 100.0,
                0.2);
    expect_rel("unbalance V1 magnitude", unb.seq_v1_rms, 220.0 * 2.8 / 3.0, 0.01);
    printf("evidence unbalance 0.8pu: V1=%.3fV V2=%.3fV V0=%.3fV "
           "unbal_v=%.4f%% (expect 7.1429%%) zero_seq=%.4f%% (expect 7.1429%%)\n",
           unb.seq_v1_rms, unb.seq_v2_rms, unb.seq_v0_rms, unb.unbalance_v_pct,
           unb.zero_seq_v_pct);
}

static void run_event_scenario(const event_sig_t *esig, int total_frames,
                               wpq_features_t *last_feat) {
    begin_test();
    (void)push_generic(&g_state, gen_event_signal, (void *)esig, total_frames,
                       true, last_feat);
}

static void check_event_sag(void) {
    /* Sag: 8 cycles normal + 6 cycles Va 0.5 pu + 4 cycles recovery. */
    {
        event_sig_t e = {0};
        e.seg_count = 3;
        e.seg[0].frames = 8 * 256;
        e.seg[0].va = 1.0;
        e.seg[0].vb = 1.0;
        e.seg[0].vc = 1.0;
        e.seg[1].frames = 6 * 256;
        e.seg[1].va = 0.5;
        e.seg[1].vb = 1.0;
        e.seg[1].vc = 1.0;
        e.seg[2].frames = 4 * 256;
        e.seg[2].va = 1.0;
        e.seg[2].vb = 1.0;
        e.seg[2].vc = 1.0;
        int total = (8 + 6 + 4) * 256;
        wpq_features_t last;
        run_event_scenario(&e, total, &last);
        expect_true("sag one event", g_event_count == 1);
        if (g_event_count >= 1) {
            wpq_event_t ev = g_events[0];
            expect_true("sag type", ev.type == WPQ_EVENT_SAG);
            expect_true("sag worst phase A", ev.worst_phase == 0);
            expect_near("sag extreme pu", ev.extreme_pu, 0.5, 0.03);
            expect_near("sag duration cycles", ev.duration_cycles, 6.0, 1.0);
            expect_true("sag category instantaneous",
                        ev.category == WPQ_DURATION_INSTANTANEOUS);
            expect_true("sag quality valid", !ev.quality_invalid);
            expect_true("sag capture armed", ev.capture_armed);
            char detail[WPQ_DETAIL_MAX];
            size_t dlen = wpq_format_event_detail(&ev, 1, detail, sizeof(detail));
            expect_true("sag detail length", dlen < 128 && strlen(detail) < 128);
            expect_true("sag detail text",
                        strstr(detail, "type=sag") != NULL &&
                            strstr(detail, "extreme_pu=0.500") != NULL &&
                            strstr(detail, "category=instantaneous") != NULL &&
                            strstr(detail, "capture=1") != NULL);
            printf("evidence sag: type=%s phase=%c extreme=%.3fpu "
                   "duration=%.2fcyc/%.1fms category=%s detail='%s' (%zu)\n",
                   wpq_event_type_name(ev.type), 'A' + ev.worst_phase,
                   ev.extreme_pu, ev.duration_cycles, ev.duration_ms,
                   wpq_duration_category_name(ev.category), detail, dlen);
        }
        expect_true("sag capture ready", wpq_capture_ready(&g_state));
        expect_true("sag capture armed flag", wpq_capture_armed(&g_state));
        expect_true("sag capture trigger seq",
                    wpq_capture_trigger_seq(&g_state) > 0);
        /* Pre-trigger window: offsets -900..-645 are 1024+ frames of normal. */
        double pre_sq = 0.0;
        int pre_ok = 1;
        for (int off = -900; off <= -645; off++) {
            float s = 0.0f;
            if (wpq_capture_get(&g_state, WPQ_CH_VA, off, &s) != 0) {
                pre_ok = 0;
                break;
            }
            pre_sq += (double)s * s;
        }
        expect_true("sag capture pre readable", pre_ok);
        double pre_rms = sqrt(pre_sq / 256.0);
        expect_near("sag capture pre rms", pre_rms, 220.0, 4.4);
        /* Oldest retained pre-trigger frame: offset -1024 must be readable
         * when at least 1024 frames precede the trigger. */
        float pre_edge = 0.0f;
        expect_true("sag capture pre readable at -1024",
                    wpq_capture_get(&g_state, WPQ_CH_VA, -1024, &pre_edge) == 0 &&
                        isfinite((double)pre_edge));
        /* Post-trigger window: offsets +256..+511 lie inside the 0.5 pu sag. */
        double post_sq = 0.0;
        int post_ok = 1;
        for (int off = 256; off <= 511; off++) {
            float s = 0.0f;
            if (wpq_capture_get(&g_state, WPQ_CH_VA, off, &s) != 0) {
                post_ok = 0;
                break;
            }
            post_sq += (double)s * s;
        }
        expect_true("sag capture post readable", post_ok);
        double post_rms = sqrt(post_sq / 256.0);
        expect_near("sag capture post rms", post_rms, 110.0, 2.2);
        float dummy = 0.0f;
        expect_true("capture rejects out of range low",
                    wpq_capture_get(&g_state, WPQ_CH_VA, -1025, &dummy) == -1);
        expect_true("capture rejects out of range high",
                    wpq_capture_get(&g_state, WPQ_CH_VA, 2049, &dummy) == -1);
        expect_true("capture rejects bad channel",
                    wpq_capture_get(&g_state, 6, 0, &dummy) == -1);
        printf("evidence capture: ready=%d trigger_seq=%llu pre_rms=%.2fV "
               "post_rms=%.2fV\n",
               wpq_capture_ready(&g_state) ? 1 : 0,
               (unsigned long long)wpq_capture_trigger_seq(&g_state), pre_rms,
               post_rms);
    }
}

static void check_event_swell(void) {
    /* Swell: 8 cycles normal + 4 cycles Va 1.25 pu + 4 cycles recovery. */
    {
        event_sig_t e = {0};
        e.seg_count = 3;
        e.seg[0].frames = 8 * 256;
        e.seg[0].va = 1.0;
        e.seg[0].vb = 1.0;
        e.seg[0].vc = 1.0;
        e.seg[1].frames = 4 * 256;
        e.seg[1].va = 1.25;
        e.seg[1].vb = 1.0;
        e.seg[1].vc = 1.0;
        e.seg[2].frames = 8 * 256;
        e.seg[2].va = 1.0;
        e.seg[2].vb = 1.0;
        e.seg[2].vc = 1.0;
        int total = (8 + 4 + 8) * 256;
        run_event_scenario(&e, total, NULL);
        expect_true("swell one event", g_event_count == 1);
        if (g_event_count >= 1) {
            wpq_event_t ev = g_events[0];
            expect_true("swell type", ev.type == WPQ_EVENT_SWELL);
            expect_true("swell worst phase A", ev.worst_phase == 0);
            expect_near("swell extreme pu", ev.extreme_pu, 1.25, 0.03);
            expect_near("swell duration cycles", ev.duration_cycles, 4.0, 1.0);
            expect_true("swell category instantaneous",
                        ev.category == WPQ_DURATION_INSTANTANEOUS);
            printf("evidence swell: type=%s phase=%c extreme=%.3fpu "
                   "duration=%.2fcyc/%.1fms category=%s\n",
                   wpq_event_type_name(ev.type), 'A' + ev.worst_phase,
                   ev.extreme_pu, ev.duration_cycles, ev.duration_ms,
                   wpq_duration_category_name(ev.category));
        }
        expect_true("swell capture ready", wpq_capture_ready(&g_state));
        double swell_sq = 0.0;
        int swell_ok = 1;
        for (int off = 256; off <= 511; off++) {
            float s = 0.0f;
            if (wpq_capture_get(&g_state, WPQ_CH_VA, off, &s) != 0) {
                swell_ok = 0;
                break;
            }
            swell_sq += (double)s * s;
        }
        expect_true("swell capture post readable", swell_ok);
        double swell_rms = sqrt(swell_sq / 256.0);
        expect_near("swell capture post rms", swell_rms, 275.0, 5.5);
        printf("evidence swell capture: post_rms=%.2fV (expect 275.00V)\n",
               swell_rms);
    }
}

static void check_event_interruption(void) {
    /* Interruption: 8 cycles normal + 40 cycles Va 0.05 pu + 4 cycles. */
    {
        event_sig_t e = {0};
        e.seg_count = 3;
        e.seg[0].frames = 8 * 256;
        e.seg[0].va = 1.0;
        e.seg[0].vb = 1.0;
        e.seg[0].vc = 1.0;
        e.seg[1].frames = 40 * 256;
        e.seg[1].va = 0.05;
        e.seg[1].vb = 1.0;
        e.seg[1].vc = 1.0;
        e.seg[2].frames = 4 * 256;
        e.seg[2].va = 1.0;
        e.seg[2].vb = 1.0;
        e.seg[2].vc = 1.0;
        int total = (8 + 40 + 4) * 256;
        run_event_scenario(&e, total, NULL);
        expect_true("interruption one event", g_event_count == 1);
        if (g_event_count >= 1) {
            wpq_event_t ev = g_events[0];
            expect_true("interruption type",
                        ev.type == WPQ_EVENT_INTERRUPTION);
            expect_true("interruption worst phase A", ev.worst_phase == 0);
            expect_near("interruption extreme pu", ev.extreme_pu, 0.05, 0.03);
            expect_near("interruption duration cycles", ev.duration_cycles, 40.0,
                        1.0);
            expect_true("interruption category momentary",
                        ev.category == WPQ_DURATION_MOMENTARY);
            printf("evidence interruption: type=%s phase=%c extreme=%.3fpu "
                   "duration=%.2fcyc/%.1fms category=%s\n",
                   wpq_event_type_name(ev.type), 'A' + ev.worst_phase,
                   ev.extreme_pu, ev.duration_cycles, ev.duration_ms,
                   wpq_duration_category_name(ev.category));
        }
    }
}

static void check_event_normal_band(void) {
    /* 0.95 pu stays inside the normal band: no event. */
    {
        event_sig_t e = {0};
        e.seg_count = 3;
        e.seg[0].frames = 4 * 256;
        e.seg[0].va = 1.0;
        e.seg[0].vb = 1.0;
        e.seg[0].vc = 1.0;
        e.seg[1].frames = 4 * 256;
        e.seg[1].va = 0.95;
        e.seg[1].vb = 1.0;
        e.seg[1].vc = 1.0;
        e.seg[2].frames = 2 * 256;
        e.seg[2].va = 1.0;
        e.seg[2].vb = 1.0;
        e.seg[2].vc = 1.0;
        run_event_scenario(&e, 10 * 256, NULL);
        expect_true("0.95pu no event", g_event_count == 0);
        expect_true("0.95pu event count 0", wpq_event_count(&g_state) == 0);
        printf("evidence 0.95pu: events=%d (expect 0)\n", g_event_count);
    }
}

static void check_event_merge(void) {
    /* Multi-phase simultaneous sag merges into one event, worst phase A. */
    {
        event_sig_t e = {0};
        e.seg_count = 3;
        e.seg[0].frames = 8 * 256;
        e.seg[0].va = 1.0;
        e.seg[0].vb = 1.0;
        e.seg[0].vc = 1.0;
        e.seg[1].frames = 4 * 256;
        e.seg[1].va = 0.5;
        e.seg[1].vb = 0.6;
        e.seg[1].vc = 1.0;
        e.seg[2].frames = 4 * 256;
        e.seg[2].va = 1.0;
        e.seg[2].vb = 1.0;
        e.seg[2].vc = 1.0;
        run_event_scenario(&e, 16 * 256, NULL);
        expect_true("merge one event", g_event_count == 1);
        if (g_event_count >= 1) {
            wpq_event_t ev = g_events[0];
            expect_true("merge type sag", ev.type == WPQ_EVENT_SAG);
            expect_true("merge worst phase A", ev.worst_phase == 0);
            expect_near("merge extreme pu", ev.extreme_pu, 0.5, 0.03);
            printf("evidence merge phases A/B: events=%d worst=%c extreme=%.3fpu\n",
                   g_event_count, 'A' + ev.worst_phase, ev.extreme_pu);
        }
    }
}

static void check_event_detail_truncation(void) {
    /* Formatting truncation safety. */
    {
        wpq_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = WPQ_EVENT_INTERRUPTION;
        ev.worst_phase = 1;
        ev.extreme_pu = 0.05;
        ev.duration_ms = 810.0;
        ev.duration_cycles = 40.5;
        ev.category = WPQ_DURATION_MOMENTARY;
        char detail[WPQ_DETAIL_MAX];
        size_t dlen = wpq_format_event_detail(&ev, 1, detail, sizeof(detail));
        expect_true("interruption detail <128", dlen < 128 && strlen(detail) < 128);
        char tiny[8];
        size_t tlen = wpq_format_event_detail(&ev, 1, tiny, sizeof(tiny));
        expect_true("detail truncation safe",
                    tlen == sizeof(tiny) - 1 && strlen(tiny) == sizeof(tiny) - 1 &&
                        tiny[sizeof(tiny) - 1] == '\0');
    }
}

static void test_events(void) {
    printf("-- IEEE 1159 events + capture --\n");
    check_event_sag();
    check_event_swell();
    check_event_interruption();
    check_event_normal_band();
    check_event_merge();
    check_event_detail_truncation();
}

static void test_dc(void) {
    printf("-- DC bias --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.dc[WPQ_CH_VA] = 20.0;
    sig.n_harm[WPQ_CH_VA] = 1;
    sig.harm_order[WPQ_CH_VA][0] = 5;
    sig.harm_pct[WPQ_CH_VA][0] = 10.0;
    sig.harm_phase_deg[WPQ_CH_VA][0] = 25.0;
    (void)push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    wpq_features_t f = g_feat;
    expect_near("DC component", f.ch[WPQ_CH_VA].dc, 20.0, 0.5);
    expect_near("DC does not pollute THD", f.ch[WPQ_CH_VA].thd_pct, 10.0, 0.3);
    expect_rel("DC fundamental mag", f.ch[WPQ_CH_VA].fund_mag_rms, 220.0, 0.01);
    double want_rms = sqrt(220.0 * 220.0 + 22.0 * 22.0 + 20.0 * 20.0);
    expect_rel("DC total RMS", f.ch[WPQ_CH_VA].rms, want_rms, 0.01);
    printf("evidence DC: dc=%.3fV (expect 20.000) THD=%.4f%% (expect 10.000%%) "
           "fund=%.3fV rms=%.3fV\n",
           f.ch[WPQ_CH_VA].dc, f.ch[WPQ_CH_VA].thd_pct,
           f.ch[WPQ_CH_VA].fund_mag_rms, f.ch[WPQ_CH_VA].rms);
}

static void test_noise(void) {
    printf("-- deterministic noise (SNR 40 dB) --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.n_harm[WPQ_CH_VA] = 1;
    sig.harm_order[WPQ_CH_VA][0] = 5;
    sig.harm_pct[WPQ_CH_VA][0] = 10.0;
    sig.harm_phase_deg[WPQ_CH_VA][0] = 5.0;
    double signal_rms = sqrt(220.0 * 220.0 + 22.0 * 22.0);
    sig.noise_rms = signal_rms / 100.0; /* 40 dB SNR */
    sig.rng = 0x12345678u;
    (void)push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    wpq_features_t f = g_feat;
    expect_near("noise f1", f.f1_hz, 50.0, 0.1);
    expect_near("noise THD", f.ch[WPQ_CH_VA].thd_pct, 10.0, 0.5);
    expect_rel("noise fundamental mag", f.ch[WPQ_CH_VA].fund_mag_rms, 220.0,
               0.01);
    printf("evidence noise SNR=40dB: f1=%.4fHz THD=%.4f%% (expect 10.0%% +-0.5) "
           "fund=%.3fV\n",
           f.f1_hz, f.ch[WPQ_CH_VA].thd_pct, f.ch[WPQ_CH_VA].fund_mag_rms);
}

static void test_drop(void) {
    printf("-- dropped samples (seq jump 100) --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.n_harm[WPQ_CH_VA] = 1;
    sig.harm_order[WPQ_CH_VA][0] = 5;
    sig.harm_pct[WPQ_CH_VA][0] = 10.0;
    (void)push_generic(&g_state, gen_sig, &sig, 512, false, NULL);
    g_seq += 100; /* skip 100 sequence numbers => 100 dropped frames */
    int valid = push_generic(&g_state, gen_sig, &sig, 512, false, NULL);
    expect_true("drop window invalid", valid == -1);
    expect_true("drop features invalid", !g_feat.valid);
    expect_true("drop quality gap flag",
                (g_feat.quality_flags & WPQ_QUALITY_WINDOW_GAP) != 0);
    expect_true("drop no fake features",
                g_feat.ch[WPQ_CH_VA].fund_mag_rms == 0.0f &&
                    g_feat.f1_valid == false);
    expect_true("drop frame count", wpq_drop_frames(&g_state) == 100);
    expect_true("drop no events", wpq_event_count(&g_state) == 0);
    uint64_t drops = wpq_drop_frames(&g_state);
    uint32_t flags = g_feat.quality_flags;
    /* Next full window after the gap is clean again. */
    (void)push_generic(&g_state, gen_sig, &sig, WPQ_N, false, NULL);
    expect_true("post-drop window valid", g_feat.valid);
    expect_near("post-drop THD", g_feat.ch[WPQ_CH_VA].thd_pct, 10.0, 0.3);
    printf("evidence drop: drop_frames=%llu invalid_flags=%u valid=0 "
           "next_window_valid=%d next_THD=%.4f%%\n",
           (unsigned long long)drops, (unsigned)flags,
           g_feat.valid ? 1 : 0, g_feat.ch[WPQ_CH_VA].thd_pct);
}

static void test_nonfinite(void) {
    printf("-- NaN/Inf rejection --\n");
    begin_test();
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.n_harm[WPQ_CH_VA] = 1;
    sig.harm_order[WPQ_CH_VA][0] = 5;
    sig.harm_pct[WPQ_CH_VA][0] = 10.0;
    (void)push_generic(&g_state, gen_sig, &sig, 10, false, NULL);
    wpq_event_t ev;
    memset(&ev, 0, sizeof(ev));
    float bad[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    bad[WPQ_CH_VA] = NAN;
    g_seq++;
    int rc1 = wpq_push(&g_state, g_seq, bad, &g_feat, &ev);
    float bad2[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    bad2[WPQ_CH_IC] = INFINITY;
    g_seq++;
    int rc2 = wpq_push(&g_state, g_seq, bad2, &g_feat, &ev);
    expect_true("NaN rejected", rc1 == WPQ_PUSH_REJECTED);
    expect_true("Inf rejected", rc2 == WPQ_PUSH_REJECTED);
    expect_true("rejected count", wpq_rejected_frames(&g_state) == 2);
    expect_true("nonfinite no drop mark", wpq_drop_frames(&g_state) == 0);
    /* Remaining 1014 valid frames complete the window without pollution. */
    int valid = push_generic(&g_state, gen_sig, &sig, 1014, false, NULL);
    expect_true("post-NaN window valid", valid == 1);
    expect_true("post-NaN no gap flag", g_feat.valid &&
                                            g_feat.quality_flags == WPQ_QUALITY_OK);
    expect_near("post-NaN THD", g_feat.ch[WPQ_CH_VA].thd_pct, 10.0, 0.3);
    printf("evidence NaN/Inf: rejected=%llu drop=%llu window_valid=%d "
           "THD=%.4f%%\n",
           (unsigned long long)wpq_rejected_frames(&g_state),
           (unsigned long long)wpq_drop_frames(&g_state),
           g_feat.valid ? 1 : 0, g_feat.ch[WPQ_CH_VA].thd_pct);
}

static void gen_square(void *ctx, int n, const wpq_config_t *cfg, float out[6]) {
    double amp = *(const double *)ctx;
    double phase = 2.0 * TEST_PI * 50.0 * ((double)n / cfg->fs);
    for (int ch = 0; ch < 6; ch++) out[ch] = 0.0f;
    out[WPQ_CH_VA] = (float)(amp * (cos(phase) >= 0.0 ? 1.0 : -1.0));
}

static void test_square(void) {
    printf("-- distorted square wave --\n");
    begin_test();
    double amp = 1.0;
    (void)push_generic(&g_state, gen_square, &amp, WPQ_N, false, NULL);
    wpq_features_t f = g_feat;
    /* series: sign(cos x) = (4/pi) [cos x - cos 3x/3 + cos 5x/5 - ...]
     * fundamental RMS = 4/(pi*sqrt(2)) * amp; odd harmonic n ratio = 1/n.
     * Truncated series THD (h = 3..49 odd): 100*sqrt(sum 1/h^2). */
    double fund_want = 4.0 / (TEST_PI * TEST_SQRT2) * amp;
    double series = 0.0;
    for (int h = 3; h <= 49; h += 2) series += 1.0 / ((double)h * (double)h);
    double thd_want = 100.0 * sqrt(series);
    expect_rel("square fundamental", f.ch[WPQ_CH_VA].fund_mag_rms, fund_want,
               0.01);
    expect_near("square THD vs series", f.ch[WPQ_CH_VA].thd_pct, thd_want, 0.5);
    expect_rel("square 3rd pct", f.ch[WPQ_CH_VA].harm_pct[3], 100.0 / 3.0,
               0.02);
    expect_near("square f1", f.f1_hz, 50.0, 0.05);
    printf("evidence square: fund=%.4f (expect %.4f) THD=%.4f%% "
           "(series h3..49 expect %.4f%%, full %.4f%%) 3rd=%.2f%%\n",
           f.ch[WPQ_CH_VA].fund_mag_rms, fund_want,
           f.ch[WPQ_CH_VA].thd_pct, thd_want,
           100.0 * sqrt(TEST_PI * TEST_PI / 8.0 - 1.0),
           f.ch[WPQ_CH_VA].harm_pct[3]);
}

static void gen_zero(void *ctx, int n, const wpq_config_t *cfg, float out[6]) {
    (void)ctx;
    (void)n;
    (void)cfg;
    for (int ch = 0; ch < 6; ch++) out[ch] = 0.0f;
}

static void test_zero(void) {
    printf("-- all-zero input --\n");
    begin_test();
    int valid = push_generic(&g_state, gen_zero, NULL, WPQ_N, false, NULL);
    wpq_features_t f = g_feat;
    expect_true("zero window valid data", valid == 1 && f.valid);
    expect_true("zero f1 invalid", !f.f1_valid);
    expect_true("zero no-fundamental flag",
                (f.quality_flags & WPQ_QUALITY_NO_FUNDAMENTAL) != 0);
    expect_true("zero THD value 0", f.ch[WPQ_CH_VA].thd_pct == 0.0f &&
                                        f.ch[WPQ_CH_VB].thd_pct == 0.0f &&
                                        f.ch[WPQ_CH_VC].thd_pct == 0.0f);
    expect_true("zero THD invalid", !f.ch[WPQ_CH_VA].thd_valid &&
                                        !f.ch[WPQ_CH_VA].fundamental_valid);
    expect_true("zero unbalance invalid", !f.unbalance_v_valid &&
                                              !f.unbalance_i_valid);
    expect_true("zero no events", wpq_event_count(&g_state) == 0);
    char summary[160];
    size_t n = wpq_format_summary(&f, summary, sizeof(summary));
    expect_true("zero summary bounded", n > 0 && n < sizeof(summary));
    printf("evidence zero: valid=%d f1_valid=%d flags=%u THD=%.1f%% "
           "summary='%s'\n",
           f.valid ? 1 : 0, f.f1_valid ? 1 : 0, (unsigned) f.quality_flags,
           (double)f.ch[WPQ_CH_VA].thd_pct, summary);
}

static void test_init_validation(void) {
    printf("-- init validation --\n");
    static wpq_state_t st;
    wpq_config_t cfg;
    expect_true("init NULL state rejected",
                wpq_init(NULL, &wpq_default_config) == -1);
    cfg = wpq_default_config;
    expect_true("init default cfg ok", wpq_init(&st, &cfg) == 0);
    expect_near("init default cfg fs", st.cfg.fs, 12800.0, 1e-9);
    expect_true("init NULL cfg ok", wpq_init(&st, NULL) == 0);
    expect_near("init NULL cfg v_nominal", st.cfg.v_nominal_rms, 220.0, 1e-9);

    memset(&cfg, 0, sizeof(cfg));
    expect_true("init all-zero cfg rejected", wpq_init(&st, &cfg) == -1);
    expect_near("init reject zeroes fs", st.cfg.fs, 0.0, 0.0);
    expect_near("init reject zeroes hann_sum", st.hann_sum, 0.0, 0.0);

    cfg = wpq_default_config;
    cfg.fs = 0.0;
    expect_true("init fs=0 rejected", wpq_init(&st, &cfg) == -1);
    expect_near("init fs=0 state zeroed", st.cfg.fs, 0.0, 0.0);
    cfg = wpq_default_config;
    cfg.fs = -1.0;
    expect_true("init fs<0 rejected", wpq_init(&st, &cfg) == -1);
    cfg = wpq_default_config;
    cfg.fs = NAN;
    expect_true("init fs=NaN rejected", wpq_init(&st, &cfg) == -1);
    cfg = wpq_default_config;
    cfg.fs = INFINITY;
    expect_true("init fs=Inf rejected", wpq_init(&st, &cfg) == -1);
    cfg = wpq_default_config;
    cfg.v_nominal_rms = 0.0;
    expect_true("init v_nominal_rms=0 rejected", wpq_init(&st, &cfg) == -1);
    cfg = wpq_default_config;
    cfg.f_nominal = 0.0;
    expect_true("init f_nominal=0 rejected", wpq_init(&st, &cfg) == -1);
    expect_near("init rejected cfg leaves state zero",
                st.cfg.v_nominal_rms, 0.0, 0.0);
}

static void test_bench(void) {
    printf("-- bench (100 windows) --\n");
    begin_test();
    static float block[WPQ_N][6];
    sig_t sig;
    sig_balanced(&sig, 50.0);
    sig.n_harm[WPQ_CH_VA] = 1;
    sig.harm_order[WPQ_CH_VA][0] = 5;
    sig.harm_pct[WPQ_CH_VA][0] = 10.0;
    for (int n = 0; n < WPQ_N; n++) {
        gen_sig(&sig, n, &g_state.cfg, block[n]);
    }
    const int bench_windows = 100;
    struct timespec t0;
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int windows = 0;
    for (int w = 0; w < bench_windows; w++) {
        for (int n = 0; n < WPQ_N; n++) {
            g_seq++;
            wpq_event_t ev;
            memset(&ev, 0, sizeof(ev));
            int rc = wpq_push(&g_state, g_seq, block[n], &g_feat, &ev);
            if (rc & WPQ_PUSH_WINDOW) windows++;
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double elapsed_us = (double)(t1.tv_sec - t0.tv_sec) * 1e6 +
                        (double)(t1.tv_nsec - t0.tv_nsec) / 1e3;
    double us_per_window = elapsed_us / (double)(windows > 0 ? windows : 1);
    double realtime_factor = 80000.0 / us_per_window; /* 80 ms window */
    expect_true("bench 100 windows", windows == bench_windows);
    /* Regression guard only (half of the 80 ms window period, with margin
     * for an unoptimised -O0 build), not a performance claim. */
    if (!(us_per_window < 40000.0)) {
        fprintf(stderr, "FAIL bench bound: %.1f us/window >= 40000 us\n",
                us_per_window);
        g_failures++;
    }
    printf("evidence bench: %d windows in %.1f ms => %.1f us/window, "
           "realtime x%.1f (80ms window, regression bound <40000 us/window)\n",
           windows, elapsed_us / 1000.0, us_per_window, realtime_factor);
    printf("evidence sizeof: sizeof(wpq_state_t)=%zu bytes (<=131072, "
           "ring=%zu hann=%zu workspace=%zu)\n",
           sizeof(wpq_state_t), sizeof(g_state.ring), sizeof(g_state.hann),
           sizeof(g_state.re) + sizeof(g_state.im));
    expect_true("state sizeof <=128KiB",
                sizeof(wpq_state_t) <= 128u * 1024u);
}

int main(void) {
    test_harmonics();
    test_frequency_offset();
    test_phase();
    test_unbalance();
    test_events();
    test_dc();
    test_noise();
    test_drop();
    test_nonfinite();
    test_square();
    test_zero();
    test_init_validation();
    test_bench();
    if (g_failures) {
        fprintf(stderr, "waveform-pq test FAIL (%d failures)\n", g_failures);
        return 1;
    }
    printf("waveform-pq test PASS\n");
    return 0;
}
