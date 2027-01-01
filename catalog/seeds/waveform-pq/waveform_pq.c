/* waveform-pq pure analysis core.  See waveform_pq.h for the contract.
 *
 * Per completed 1024-frame window:
 *   1. remove the per-channel mean (DC reported separately),
 *   2. estimate f1 on the strongest voltage channel: radix-2 FFT of the
 *      Hann-windowed signal -> coarse peak bin with 3-point log-parabolic
 *      interpolation -> bounded ternary search on the exact-frequency DFT
 *      magnitude (equivalent to sub-bin interpolation, << 0.05 Hz error),
 *   3. for every channel run exact-frequency DFTs at h*f1 (h = 1..50) using
 *      a double-precision rotation recurrence and correct the Hann coherent
 *      gain (|X| = A_rms * sum(w) / sqrt(2) -> A_rms = |X| * sqrt(2)/sum(w)),
 *      yielding RMS harmonic magnitudes, THD and phases relative to the
 *      window start,
 *   4. derive V0/V1/V2 and I0/I1/I2 symmetrical components from the
 *      fundamental RMS phasors.
 *
 * Event detection refreshes every half cycle (128 accepted frames) on the
 * one-cycle (256-frame) sliding RMS of each voltage phase, with the IEEE
 * 1159 thresholds and recovery hysteresis documented in update_events().
 * The same ring keeps the last 4096 frames for fault capture (-1024 .. +2048
 * frames around the event trigger).
 */
#include "waveform_pq.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define WPQ_PI 3.14159265358979323846
#define WPQ_SQRT2 1.41421356237309504880
#define WPQ_SQRT3 1.73205080756887729353

const wpq_config_t wpq_default_config = {
    .fs = 12800.0,
    .f_nominal = 50.0,
    .f_min = 45.0,
    .f_max = 55.0,
    .v_nominal_rms = 220.0,
    .i_nominal_rms = 5.0,
    .sag_start_pu = 0.9,
    .sag_recover_pu = 0.92,
    .swell_start_pu = 1.1,
    .swell_recover_pu = 1.08,
    .interruption_pu = 0.1,
};

int wpq_init(wpq_state_t *st, const wpq_config_t *cfg) {
    if (!st) return -1;
    memset(st, 0, sizeof(*st));
    if (!cfg) cfg = &wpq_default_config;
    if (!isfinite(cfg->fs) || cfg->fs <= 0.0 ||
        !isfinite(cfg->v_nominal_rms) || cfg->v_nominal_rms <= 0.0 ||
        !isfinite(cfg->f_nominal) || cfg->f_nominal <= 0.0) {
        return -1;
    }
    st->cfg = *cfg;
    for (int n = 0; n < WPQ_N; n++) {
        double w = 0.5 * (1.0 - cos(2.0 * WPQ_PI * (double)n / (double)WPQ_N));
        st->hann[n] = (float)w;
        st->hann_sum += (double)st->hann[n];
    }
    wpq_reset(st);
    return 0;
}

void wpq_reset(wpq_state_t *st) {
    if (!st) return;
    memset(st->ring, 0, sizeof(st->ring));
    memset(st->re, 0, sizeof(st->re));
    memset(st->im, 0, sizeof(st->im));
    st->frame_count = 0;
    st->last_seq = 0;
    st->have_last_seq = false;
    st->drop_frames = 0;
    st->rejected_frames = 0;
    st->last_gap_index = 0;
    st->have_gap = false;
    st->window_count = 0;
    for (int i = 0; i < 3; i++) {
        st->phase_state[i] = WPQ_PHASE_NORMAL;
        st->min_pu[i] = 1.0;
        st->max_pu[i] = 1.0;
    }
    st->event_active = false;
    memset(&st->active_event, 0, sizeof(st->active_event));
    memset(&st->last_event, 0, sizeof(st->last_event));
    st->have_last_event = false;
    st->event_count = 0;
    st->transient_count = 0;
    st->capture_armed = false;
    st->capture_ready = false;
    st->capture_trigger_index = 0;
    st->capture_trigger_seq = 0;
}

static double clampd(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double ring_sample(const wpq_state_t *st, uint64_t frame_index, int ch) {
    return (double)st->ring[ch][frame_index & (uint64_t)(WPQ_RING_FRAMES - 1)];
}

/* Radix-2 iterative FFT in place (N must be a power of two). */
static void fft_radix2(double *re, double *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double tr = re[i];
            re[i] = re[j];
            re[j] = tr;
            double ti = im[i];
            im[i] = im[j];
            im[j] = ti;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * WPQ_PI / (double)len;
        double wlen_r = cos(ang);
        double wlen_i = sin(ang);
        for (int i = 0; i < n; i += len) {
            double wr = 1.0;
            double wi = 0.0;
            for (int j = 0; j < len / 2; j++) {
                int u = i + j;
                int v = u + len / 2;
                double vr = re[v] * wr - im[v] * wi;
                double vi = re[v] * wi + im[v] * wr;
                double ur = re[u];
                double ui = im[u];
                re[u] = ur + vr;
                im[u] = ui + vi;
                re[v] = ur - vr;
                im[v] = ui - vi;
                double nr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nr;
            }
        }
    }
}

/* Exact-frequency DFT via the Goertzel recurrence (1 multiply + 2 adds per
 * sample instead of an explicit complex rotation).  The recurrence output is
 *   R = s[N-1] - exp(-j*w) * s[N-2] = exp(+j*w*(N-1)) * X(w),
 * where w = 2*pi*f/fs and X(w) = sum_n x[n] * exp(-j*w*n); |R| = |X|, and the
 * unit phase factor is removed for phase-sensitive callers. */
static void goertzel_recurrence(const double *x, int n, double freq, double fs,
                                double *r_re, double *r_im, double *w_out,
                                double *cosw_out, double *sinw_out) {
    double w = 2.0 * WPQ_PI * freq / fs;
    double cw = cos(w);
    double sw = sin(w);
    double coeff = 2.0 * cw;
    double s1 = 0.0;
    double s2 = 0.0;
    for (int i = 0; i < n; i++) {
        double s = x[i] + coeff * s1 - s2;
        s2 = s1;
        s1 = s;
    }
    *r_re = s1 - cw * s2;
    *r_im = sw * s2;
    if (w_out) *w_out = w;
    if (cosw_out) *cosw_out = cw;
    if (sinw_out) *sinw_out = sw;
}

static void dft_at(const double *x, int n, double freq, double fs,
                   double *out_re, double *out_im) {
    double rr = 0.0;
    double ri = 0.0;
    double w = 0.0;
    goertzel_recurrence(x, n, freq, fs, &rr, &ri, &w, NULL, NULL);
    double ang = w * (double)(n - 1);
    double ca = cos(ang);
    double sa = sin(ang);
    /* Multiply R by exp(-j*ang). */
    *out_re = rr * ca + ri * sa;
    *out_im = ri * ca - rr * sa;
}

static double dft_mag_sq(const double *x, int n, double freq, double fs) {
    double rr = 0.0;
    double ri = 0.0;
    goertzel_recurrence(x, n, freq, fs, &rr, &ri, NULL, NULL, NULL);
    return rr * rr + ri * ri;
}

static void estimate_frequency(wpq_state_t *st, double *f1_out, bool *valid_out,
                               bool *out_of_range_out, uint32_t *flags) {
    const wpq_config_t *cfg = &st->cfg;
    uint64_t e = st->frame_count;
    uint64_t start = e - WPQ_N;
    double best_energy = -1.0;
    int best_ch = 0;
    double best_mean = 0.0;

    for (int ch = 0; ch < 3; ch++) {
        double sum = 0.0;
        double sum_sq = 0.0;
        for (int i = 0; i < WPQ_N; i++) {
            double v = ring_sample(st, start + (uint64_t)i, ch);
            sum += v;
            sum_sq += v * v;
        }
        double mean = sum / (double)WPQ_N;
        double energy = sum_sq - sum * sum / (double)WPQ_N;
        if (energy < 0.0) energy = 0.0;
        if (energy > best_energy) {
            best_energy = energy;
            best_ch = ch;
            best_mean = mean;
        }
    }

    double floor_rms = cfg->v_nominal_rms * 1e-6;
    double rms_ac = sqrt((best_energy > 0.0 ? best_energy : 0.0) / (double)WPQ_N);
    if (rms_ac < floor_rms) {
        *f1_out = 0.0;
        *valid_out = false;
        *out_of_range_out = false;
        *flags |= WPQ_QUALITY_NO_FUNDAMENTAL;
        return;
    }

    /* Fill the Hann-windowed selected channel into re[] and run radix-2 FFT. */
    for (int i = 0; i < WPQ_N; i++) {
        double v = ring_sample(st, start + (uint64_t)i, best_ch) - best_mean;
        st->re[i] = v * (double)st->hann[i];
        st->im[i] = 0.0;
    }
    fft_radix2(st->re, st->im, WPQ_N);

    double bin_hz = cfg->fs / (double)WPQ_N;
    int k_lo = (int)floor(cfg->f_min / bin_hz);
    int k_hi = (int)ceil(cfg->f_max / bin_hz);
    if (k_lo < 1) k_lo = 1;
    if (k_hi > WPQ_N / 2 - 1) k_hi = WPQ_N / 2 - 1;
    if (k_hi < k_lo) k_hi = k_lo;
    int peak = k_lo;
    double peak_mag = -1.0;
    for (int k = k_lo; k <= k_hi; k++) {
        double mag = sqrt(st->re[k] * st->re[k] + st->im[k] * st->im[k]);
        if (mag > peak_mag) {
            peak_mag = mag;
            peak = k;
        }
    }
    if (peak < 1) peak = 1;
    if (peak > WPQ_N / 2 - 1) peak = WPQ_N / 2 - 1;
    double a = sqrt(st->re[peak - 1] * st->re[peak - 1] +
                    st->im[peak - 1] * st->im[peak - 1]);
    double b = sqrt(st->re[peak] * st->re[peak] + st->im[peak] * st->im[peak]);
    double c = sqrt(st->re[peak + 1] * st->re[peak + 1] +
                    st->im[peak + 1] * st->im[peak + 1]);
    if (a < 1e-30) a = 1e-30;
    if (b < 1e-30) b = 1e-30;
    if (c < 1e-30) c = 1e-30;
    double la = log(a);
    double lb = log(b);
    double lc = log(c);
    double denom = la - 2.0 * lb + lc;
    double delta = 0.0;
    if (fabs(denom) > 1e-30) delta = 0.5 * (la - lc) / denom;
    delta = clampd(delta, -0.5, 0.5);
    double raw = ((double)peak + delta) * bin_hz;
    bool oor = (raw < cfg->f_min || raw > cfg->f_max);
    double coarse = clampd(raw, cfg->f_min, cfg->f_max);

    /* Refine on the exact-frequency DFT magnitude of the same windowed data. */
    for (int i = 0; i < WPQ_N; i++) {
        double v = ring_sample(st, start + (uint64_t)i, best_ch) - best_mean;
        st->re[i] = v * (double)st->hann[i];
    }
    double lo = coarse - 1.5;
    double hi = coarse + 1.5;
    if (lo < cfg->f_min) lo = cfg->f_min;
    if (hi > cfg->f_max) hi = cfg->f_max;
    if (hi <= lo) hi = lo;
    /* 3 Hz initial span / 1.5^14 ~= 0.01 Hz final interval, << 0.05 Hz. */
    for (int iter = 0; iter < 14; iter++) {
        double m1 = lo + (hi - lo) / 3.0;
        double m2 = hi - (hi - lo) / 3.0;
        if (dft_mag_sq(st->re, WPQ_N, m1, cfg->fs) <
            dft_mag_sq(st->re, WPQ_N, m2, cfg->fs)) {
            lo = m1;
        } else {
            hi = m2;
        }
    }
    double f1 = clampd(0.5 * (lo + hi), cfg->f_min, cfg->f_max);
    *f1_out = f1;
    *valid_out = true;
    *out_of_range_out = oor;
    if (oor) *flags |= WPQ_QUALITY_FREQ_OUT_OF_RANGE;
}

static double normalize_phase_deg(double deg) {
    while (deg > 180.0) deg -= 360.0;
    while (deg <= -180.0) deg += 360.0;
    return deg;
}

static void complex_mul(double ar, double ai, double br, double bi,
                        double *rr, double *ri) {
    *rr = ar * br - ai * bi;
    *ri = ar * bi + ai * br;
}

static void sym_components(const double pr[3], const double pi[3],
                           double comp_re[3], double comp_im[3]) {
    /* a = e^j120 = -1/2 + j*sqrt(3)/2, a^2 = -1/2 - j*sqrt(3)/2 */
    const double ar = -0.5;
    const double ai = WPQ_SQRT3 / 2.0;
    const double a2r = -0.5;
    const double a2i = -WPQ_SQRT3 / 2.0;
    double t0r, t0i, t1r, t1i;

    comp_re[0] = (pr[0] + pr[1] + pr[2]) / 3.0;
    comp_im[0] = (pi[0] + pi[1] + pi[2]) / 3.0;

    complex_mul(ar, ai, pr[1], pi[1], &t0r, &t0i);
    complex_mul(a2r, a2i, pr[2], pi[2], &t1r, &t1i);
    comp_re[1] = (pr[0] + t0r + t1r) / 3.0;
    comp_im[1] = (pi[0] + t0i + t1i) / 3.0;

    complex_mul(a2r, a2i, pr[1], pi[1], &t0r, &t0i);
    complex_mul(ar, ai, pr[2], pi[2], &t1r, &t1i);
    comp_re[2] = (pr[0] + t0r + t1r) / 3.0;
    comp_im[2] = (pi[0] + t0i + t1i) / 3.0;
}

static void analyze_window(wpq_state_t *st, uint64_t end_seq, uint32_t window_index,
                           wpq_features_t *out) {
    const wpq_config_t *cfg = &st->cfg;
    uint64_t e = st->frame_count;
    uint64_t start = e - WPQ_N;
    memset(out, 0, sizeof(*out));
    out->end_seq = end_seq;
    out->window_index = window_index;

    if (st->have_gap && st->last_gap_index > start) {
        out->valid = false;
        out->quality_flags = WPQ_QUALITY_WINDOW_GAP;
        return;
    }
    out->valid = true;
    out->quality_flags = WPQ_QUALITY_OK;

    double f1 = 0.0;
    bool f1_valid = false;
    bool oor = false;
    uint32_t flags = 0;
    estimate_frequency(st, &f1, &f1_valid, &oor, &flags);
    out->f1_hz = f1;
    out->f1_valid = f1_valid;
    out->f1_out_of_range = oor;
    out->quality_flags |= flags;

    double scale = WPQ_SQRT2 / st->hann_sum;
    double phasor_re[WPQ_CHANNELS];
    double phasor_im[WPQ_CHANNELS];
    memset(phasor_re, 0, sizeof(phasor_re));
    memset(phasor_im, 0, sizeof(phasor_im));

    for (int ch = 0; ch < WPQ_CHANNELS; ch++) {
        wpq_channel_features_t *cf = &out->ch[ch];
        double sum = 0.0;
        double sum_sq = 0.0;
        for (int i = 0; i < WPQ_N; i++) {
            double v = ring_sample(st, start + (uint64_t)i, ch);
            sum += v;
            sum_sq += v * v;
        }
        double mean = sum / (double)WPQ_N;
        cf->dc = (float)mean;
        cf->rms = (float)sqrt(sum_sq / (double)WPQ_N);
        if (!f1_valid) continue;

        for (int i = 0; i < WPQ_N; i++) {
            double v = ring_sample(st, start + (uint64_t)i, ch) - mean;
            st->re[i] = v * (double)st->hann[i];
        }
        double nominal = (ch < 3) ? cfg->v_nominal_rms : cfg->i_nominal_rms;
        double floor = nominal * 1e-6;

        double fr = 0.0;
        double fi = 0.0;
        dft_at(st->re, WPQ_N, f1, cfg->fs, &fr, &fi);
        double mag1 = sqrt(fr * fr + fi * fi) * scale;
        double phase1 = normalize_phase_deg(atan2(fi, fr) * 180.0 / WPQ_PI);
        phasor_re[ch] = fr * scale;
        phasor_im[ch] = fi * scale;
        cf->fund_mag_rms = (float)mag1;
        cf->fund_phase_deg = (float)phase1;
        cf->harm_mag_rms[1] = (float)mag1;
        cf->harm_phase_deg[1] = (float)phase1;
        cf->fundamental_valid = (mag1 >= floor);
        if (!cf->fundamental_valid) {
            cf->harm_pct[1] = 0.0f;
            cf->thd_pct = 0.0f;
            cf->thd_valid = false;
            continue;
        }
        cf->harm_pct[1] = 100.0f;
        double harm_sq = 0.0;
        for (int h = 2; h <= WPQ_HARMONICS; h++) {
            double hr = 0.0;
            double hi = 0.0;
            dft_at(st->re, WPQ_N, (double)h * f1, cfg->fs, &hr, &hi);
            double mag = sqrt(hr * hr + hi * hi) * scale;
            double phase = normalize_phase_deg(atan2(hi, hr) * 180.0 / WPQ_PI);
            cf->harm_mag_rms[h] = (float)mag;
            cf->harm_pct[h] = (float)(100.0 * mag / mag1);
            cf->harm_phase_deg[h] = (float)phase;
            harm_sq += mag * mag;
        }
        cf->thd_pct = (float)(100.0 * sqrt(harm_sq) / mag1);
        cf->thd_valid = true;
    }

    /* Three-phase unbalance from the fundamental RMS phasors. */
    double v_nom = cfg->v_nominal_rms;
    double i_nom = cfg->i_nominal_rms;
    if (f1_valid) {
        double vre[3], vim[3], ire[3], iim[3], cre[3], cim[3];
        for (int p = 0; p < 3; p++) {
            vre[p] = phasor_re[p];
            vim[p] = phasor_im[p];
            ire[p] = phasor_re[p + 3];
            iim[p] = phasor_im[p + 3];
        }
        sym_components(vre, vim, cre, cim);
        double mv0 = hypot(cre[0], cim[0]);
        double mv1 = hypot(cre[1], cim[1]);
        double mv2 = hypot(cre[2], cim[2]);
        out->seq_v0_rms = mv0;
        out->seq_v1_rms = mv1;
        out->seq_v2_rms = mv2;
        if (mv1 >= v_nom * 1e-6) {
            out->unbalance_v_pct = 100.0 * mv2 / mv1;
            out->zero_seq_v_pct = 100.0 * mv0 / mv1;
            out->unbalance_v_valid = true;
        }
        sym_components(ire, iim, cre, cim);
        double mi0 = hypot(cre[0], cim[0]);
        double mi1 = hypot(cre[1], cim[1]);
        double mi2 = hypot(cre[2], cim[2]);
        out->seq_i0_rms = mi0;
        out->seq_i1_rms = mi1;
        out->seq_i2_rms = mi2;
        if (mi1 >= i_nom * 1e-6) {
            out->unbalance_i_pct = 100.0 * mi2 / mi1;
            out->zero_seq_i_pct = 100.0 * mi0 / mi1;
            out->unbalance_i_valid = true;
        }
    }
}

/* IEEE 1159 phase state with recovery hysteresis. */
static wpq_phase_state_t next_phase_state(wpq_phase_state_t cur, double pu,
                                          const wpq_config_t *cfg) {
    switch (cur) {
    case WPQ_PHASE_NORMAL:
        if (pu > cfg->swell_start_pu) return WPQ_PHASE_SWELL;
        if (pu < cfg->interruption_pu) return WPQ_PHASE_INTERRUPTION;
        if (pu < cfg->sag_start_pu) return WPQ_PHASE_SAG;
        return WPQ_PHASE_NORMAL;
    case WPQ_PHASE_SAG:
        if (pu < cfg->interruption_pu) return WPQ_PHASE_INTERRUPTION;
        if (pu >= cfg->sag_recover_pu) return WPQ_PHASE_NORMAL;
        return WPQ_PHASE_SAG;
    case WPQ_PHASE_SWELL:
        if (pu <= cfg->swell_recover_pu) return WPQ_PHASE_NORMAL;
        return WPQ_PHASE_SWELL;
    case WPQ_PHASE_INTERRUPTION:
        if (pu >= cfg->interruption_pu) {
            if (pu > cfg->swell_start_pu) return WPQ_PHASE_SWELL;
            if (pu < cfg->sag_start_pu) return WPQ_PHASE_SAG;
            return WPQ_PHASE_NORMAL;
        }
        return WPQ_PHASE_INTERRUPTION;
    }
    return WPQ_PHASE_NORMAL;
}

static int event_type_rank(wpq_event_type_t t) {
    switch (t) {
    case WPQ_EVENT_INTERRUPTION: return 3;
    case WPQ_EVENT_SAG: return 2;
    case WPQ_EVENT_SWELL: return 1;
    case WPQ_EVENT_NONE: return 0;
    }
    return 0;
}

static wpq_event_type_t aggregate_type(const wpq_phase_state_t ps[3]) {
    wpq_event_type_t out = WPQ_EVENT_NONE;
    for (int p = 0; p < 3; p++) {
        wpq_event_type_t t = WPQ_EVENT_NONE;
        if (ps[p] == WPQ_PHASE_INTERRUPTION) t = WPQ_EVENT_INTERRUPTION;
        else if (ps[p] == WPQ_PHASE_SAG) t = WPQ_EVENT_SAG;
        else if (ps[p] == WPQ_PHASE_SWELL) t = WPQ_EVENT_SWELL;
        if (event_type_rank(t) > event_type_rank(out)) out = t;
    }
    return out;
}

static void refresh_worst_extreme(wpq_state_t *st) {
    wpq_event_t *ev = &st->active_event;
    if (ev->type == WPQ_EVENT_SWELL) {
        int best = 0;
        double best_val = st->max_pu[0];
        for (int p = 1; p < 3; p++) {
            if (st->max_pu[p] > best_val) {
                best_val = st->max_pu[p];
                best = p;
            }
        }
        ev->worst_phase = best;
        ev->extreme_pu = best_val;
    } else {
        int best = 0;
        double best_val = st->min_pu[0];
        for (int p = 1; p < 3; p++) {
            if (st->min_pu[p] < best_val) {
                best_val = st->min_pu[p];
                best = p;
            }
        }
        ev->worst_phase = best;
        ev->extreme_pu = best_val;
    }
}

static wpq_duration_category_t classify_duration(double cycles, double f_nominal) {
    /* IEEE 1159: instantaneous 0.5-30 cycles; momentary 30 cycles-3 s;
     * temporary 3 s-1 min; sustained > 1 min. */
    double momentary_limit = 3.0 * f_nominal;    /* 150 cycles @ 50 Hz */
    double temporary_limit = 60.0 * f_nominal;   /* 3000 cycles @ 50 Hz */
    if (cycles <= 30.0) return WPQ_DURATION_INSTANTANEOUS;
    if (cycles <= momentary_limit) return WPQ_DURATION_MOMENTARY;
    if (cycles <= temporary_limit) return WPQ_DURATION_TEMPORARY;
    return WPQ_DURATION_SUSTAINED;
}

static void update_events(wpq_state_t *st, uint64_t seq, wpq_event_t *completed,
                          bool *event_done) {
    const wpq_config_t *cfg = &st->cfg;
    uint64_t e = st->frame_count;
    if (e < WPQ_CYCLE_SAMPLES) return;
    if (e % WPQ_HALF_CYCLE_SAMPLES != 0) return;

    /* A sequence gap inside the one-cycle RMS window invalidates the RMS
     * quality: mark any active event and do not make transitions on it. */
    if (st->have_gap && st->last_gap_index > e - WPQ_CYCLE_SAMPLES) {
        if (st->event_active) st->active_event.quality_invalid = true;
        return;
    }

    double pu[3];
    uint64_t start = e - WPQ_CYCLE_SAMPLES;
    for (int p = 0; p < 3; p++) {
        double sum_sq = 0.0;
        for (int i = 0; i < WPQ_CYCLE_SAMPLES; i++) {
            double v = ring_sample(st, start + (uint64_t)i, p);
            sum_sq += v * v;
        }
        double rms = sqrt(sum_sq / (double)WPQ_CYCLE_SAMPLES);
        pu[p] = rms / cfg->v_nominal_rms;
    }

    for (int p = 0; p < 3; p++) {
        st->phase_state[p] = next_phase_state(st->phase_state[p], pu[p], cfg);
    }
    wpq_event_type_t agg = aggregate_type(st->phase_state);

    if (!st->event_active) {
        if (agg == WPQ_EVENT_NONE) return;
        st->event_active = true;
        memset(&st->active_event, 0, sizeof(st->active_event));
        st->active_event.type = agg;
        st->active_event.start_frame_seq = seq;
        st->active_event.active = true;
        st->active_event.capture_armed = true;
        for (int p = 0; p < 3; p++) {
            st->min_pu[p] = pu[p];
            st->max_pu[p] = pu[p];
        }
        refresh_worst_extreme(st);
        /* Newest event wins: re-arm fault capture at this trigger frame. */
        st->capture_armed = true;
        st->capture_ready = false;
        st->capture_trigger_index = e - 1;
        st->capture_trigger_seq = seq;
        return;
    }

    for (int p = 0; p < 3; p++) {
        if (pu[p] < st->min_pu[p]) st->min_pu[p] = pu[p];
        if (pu[p] > st->max_pu[p]) st->max_pu[p] = pu[p];
    }
    if (agg != WPQ_EVENT_NONE) {
        if (event_type_rank(agg) > event_type_rank(st->active_event.type)) {
            st->active_event.type = agg;
        }
        refresh_worst_extreme(st);
        return;
    }

    /* Recovery: complete the event. */
    wpq_event_t ev = st->active_event;
    ev.end_frame_seq = seq;
    ev.duration_frames = seq > ev.start_frame_seq ? seq - ev.start_frame_seq : 0;
    ev.duration_ms = (double)ev.duration_frames * 1000.0 / cfg->fs;
    ev.duration_cycles = (double)ev.duration_frames * cfg->f_nominal / cfg->fs;
    ev.active = false;
    if (ev.duration_cycles < 0.5) {
        ev.transient = true;
        st->transient_count++;
    } else {
        ev.category = classify_duration(ev.duration_cycles, cfg->f_nominal);
        refresh_worst_extreme(st);
        ev.worst_phase = st->active_event.worst_phase;
        ev.extreme_pu = st->active_event.extreme_pu;
        st->last_event = ev;
        st->have_last_event = true;
        st->event_count++;
        if (completed) *completed = ev;
        if (event_done) *event_done = true;
    }
    st->event_active = false;
    memset(&st->active_event, 0, sizeof(st->active_event));
    for (int p = 0; p < 3; p++) st->phase_state[p] = WPQ_PHASE_NORMAL;
}

int wpq_push(wpq_state_t *st, uint64_t seq, const float samples[WPQ_CHANNELS],
             wpq_features_t *features, wpq_event_t *completed_event) {
    if (!st || !samples) return WPQ_PUSH_REJECTED;
    for (int ch = 0; ch < WPQ_CHANNELS; ch++) {
        if (!isfinite((double)samples[ch])) {
            st->rejected_frames++;
            /* Consume the sequence number so one bad frame does not create a
             * spurious gap mark on the following window. */
            if (!st->have_last_seq || seq > st->last_seq) {
                st->last_seq = seq;
                st->have_last_seq = true;
            }
            return WPQ_PUSH_REJECTED;
        }
    }

    if (st->have_last_seq) {
        if (seq > st->last_seq + 1) {
            st->drop_frames += seq - st->last_seq - 1;
            st->last_gap_index = st->frame_count;
            st->have_gap = true;
            if (st->event_active) st->active_event.quality_invalid = true;
        } else if (seq <= st->last_seq) {
            st->drop_frames += 1;
            st->last_gap_index = st->frame_count;
            st->have_gap = true;
            if (st->event_active) st->active_event.quality_invalid = true;
        }
    }
    st->last_seq = seq;
    st->have_last_seq = true;

    uint64_t slot = st->frame_count % WPQ_RING_FRAMES;
    for (int ch = 0; ch < WPQ_CHANNELS; ch++) {
        st->ring[ch][slot] = samples[ch];
    }
    st->frame_count++;

    int flags = 0;
    bool event_done = false;
    wpq_event_t ev;
    memset(&ev, 0, sizeof(ev));
    update_events(st, seq, &ev, &event_done);
    if (event_done) {
        flags |= WPQ_PUSH_EVENT;
        if (completed_event) *completed_event = ev;
    }

    if (st->capture_armed && !st->capture_ready &&
        (st->frame_count - 1) >= st->capture_trigger_index + WPQ_CAPTURE_POST_FRAMES) {
        st->capture_ready = true;
    }

    if (st->frame_count % WPQ_N == 0) {
        flags |= WPQ_PUSH_WINDOW;
        st->window_count++;
        if (features) analyze_window(st, seq, st->window_count, features);
    }
    return flags;
}

int wpq_analyze(wpq_state_t *st, wpq_features_t *out) {
    if (!st || !out) return 0;
    if (st->frame_count < WPQ_N) return 0;
    analyze_window(st, st->last_seq, st->window_count, out);
    return 1;
}

bool wpq_active_event(const wpq_state_t *st, wpq_event_t *out) {
    if (!st || !out || !st->event_active) return false;
    *out = st->active_event;
    return true;
}

bool wpq_last_event(const wpq_state_t *st, wpq_event_t *out) {
    if (!st || !out || !st->have_last_event) return false;
    *out = st->last_event;
    return true;
}

uint64_t wpq_event_count(const wpq_state_t *st) {
    return st ? st->event_count : 0;
}

uint64_t wpq_drop_frames(const wpq_state_t *st) {
    return st ? st->drop_frames : 0;
}

uint64_t wpq_rejected_frames(const wpq_state_t *st) {
    return st ? st->rejected_frames : 0;
}

bool wpq_capture_ready(const wpq_state_t *st) {
    return st ? st->capture_ready : false;
}

bool wpq_capture_armed(const wpq_state_t *st) {
    return st ? st->capture_armed : false;
}

uint64_t wpq_capture_trigger_seq(const wpq_state_t *st) {
    return st ? st->capture_trigger_seq : 0;
}

int wpq_capture_get(const wpq_state_t *st, int channel, int64_t offset_frames,
                    float *out) {
    if (!st || !out || channel < 0 || channel >= WPQ_CHANNELS) return -1;
    if (!st->capture_armed) return -1;
    if (offset_frames < -(int64_t)WPQ_CAPTURE_PRE_FRAMES ||
        offset_frames > (int64_t)WPQ_CAPTURE_POST_FRAMES) {
        return -1;
    }
    int64_t abs_index = (int64_t)st->capture_trigger_index + offset_frames;
    if (abs_index < 0) return -1;
    uint64_t idx = (uint64_t)abs_index;
    if (idx >= st->frame_count) return -1;
    if (st->frame_count - idx > WPQ_RING_FRAMES) return -1;
    *out = st->ring[channel][idx & (uint64_t)(WPQ_RING_FRAMES - 1)];
    return 0;
}

const char *wpq_event_type_name(wpq_event_type_t type) {
    switch (type) {
    case WPQ_EVENT_SAG: return "sag";
    case WPQ_EVENT_SWELL: return "swell";
    case WPQ_EVENT_INTERRUPTION: return "interruption";
    case WPQ_EVENT_NONE: return "none";
    }
    return "none";
}

const char *wpq_duration_category_name(wpq_duration_category_t category) {
    switch (category) {
    case WPQ_DURATION_INSTANTANEOUS: return "instantaneous";
    case WPQ_DURATION_MOMENTARY: return "momentary";
    case WPQ_DURATION_TEMPORARY: return "temporary";
    case WPQ_DURATION_SUSTAINED: return "sustained";
    }
    return "unknown";
}

static float max_voltage_thd(const wpq_features_t *f) {
    float best = 0.0f;
    for (int p = 0; p < 3; p++) {
        if (f->ch[p].thd_valid && f->ch[p].thd_pct > best) {
            best = f->ch[p].thd_pct;
        }
    }
    return best;
}

size_t wpq_format_summary(const wpq_features_t *f, char *buf, size_t cap) {
    if (!buf || cap == 0) return 0;
    buf[0] = '\0';
    if (!f) return 0;
    int n = snprintf(buf, cap,
                     "f1=%.2fHz thd_v=%.1f%% unbal_v=%.1f%% rms_va=%.1fV dc_va=%.1fV",
                     f->f1_hz, (double)max_voltage_thd(f),
                     f->unbalance_v_valid ? f->unbalance_v_pct : 0.0,
                     (double)f->ch[WPQ_CH_VA].rms,
                     (double)f->ch[WPQ_CH_VA].dc);
    if (n < 0) {
        buf[0] = '\0';
        return 0;
    }
    size_t written = (size_t)n;
    if (written >= cap) written = cap - 1;
    return written;
}

size_t wpq_format_event_detail(const wpq_event_t *ev, int capture_armed,
                               char *buf, size_t cap) {
    if (!buf || cap == 0) return 0;
    buf[0] = '\0';
    if (!ev) return 0;
    const char *phase = "A";
    if (ev->worst_phase == 1) phase = "B";
    else if (ev->worst_phase == 2) phase = "C";
    int n = snprintf(buf, cap,
                     "type=%s phase=%s extreme_pu=%.3f duration_ms=%.1f "
                     "duration_cycles=%.2f category=%s capture=%d",
                     wpq_event_type_name(ev->type), phase, ev->extreme_pu,
                     ev->duration_ms, ev->duration_cycles,
                     wpq_duration_category_name(ev->category),
                     capture_armed ? 1 : 0);
    if (n < 0) {
        buf[0] = '\0';
        return 0;
    }
    size_t written = (size_t)n;
    if (written >= cap) written = cap - 1;
    return written;
}
