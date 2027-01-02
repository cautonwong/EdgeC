/* mfg-oee-vibration-pack seed: manufacturing OEE + vibration predictive
 * maintenance pure decision core.
 *
 * Pipeline (all validation is fail-closed):
 *   1. config validation (NULL / non-finite / range / threshold inversion)
 *   2. state validation (initialised magic, ring integrity, finite samples,
 *      finite non-negative counters)
 *   3. input validation (quality, finite, ranges, GOOD<=TOTAL,
 *      RUN<=PLANNED, sample bound, age, cumulative counter rollback)
 *   4. commit the sample into the caller-owned ring and update counters
 *   5. vibration features over the configured trailing window
 *      (insufficient / zero-energy window fails closed with DATA_INVALID)
 *   6. OEE factors with -1 sentinels on zero denominators
 *   7. maintenance alarm hysteresis + consecutive-window confirmation
 *
 * OEE uses cumulative counters read as a snapshot each tick, not dt
 * integration. See mfg_oee_vibration.h and README.md for the exact basis.
 */
#include "mfg_oee_vibration.h"

#include <math.h>
#include <string.h>

#define MFG_STATE_MAGIC 0x4D464731u /* "MFG1" */
#define MFG_CONFIRM_WINDOWS_MAX 10000u
#define MFG_PENDING_COUNT_MAX 1000000u

const mfg_config_t mfg_default_config = {
    .maint_high_rms = 5.0,
    .maint_low_rms = 1.0,
    .maint_hysteresis_band = 1.0,
    .confirm_windows = 2u,
    .vib_window_size = 4u,
    .max_abs_sample = 1000.0,
    .max_age_s = 60.0
};

static bool finite_all_config(const mfg_config_t *cfg) {
    return isfinite(cfg->maint_high_rms) && isfinite(cfg->maint_low_rms) &&
           isfinite(cfg->maint_hysteresis_band) &&
           isfinite(cfg->max_abs_sample) && isfinite(cfg->max_age_s);
}

bool mfg_config_valid(const mfg_config_t *cfg) {
    if (!cfg || !finite_all_config(cfg)) return false;
    if (cfg->max_abs_sample <= 0.0) return false;
    if (cfg->max_age_s <= 0.0) return false;
    if (cfg->maint_low_rms < 0.0) return false;
    if (cfg->maint_hysteresis_band < 0.0) return false;
    /* Rejects threshold inversion (high <= low) and an insufficient
     * hysteresis gap (high <= low + band) in one check. The release
     * threshold is low + band, mirroring calibration's low + hysteresis. */
    if (!(cfg->maint_high_rms >
          cfg->maint_low_rms + cfg->maint_hysteresis_band)) {
        return false;
    }
    if (cfg->confirm_windows < 1u ||
        cfg->confirm_windows > MFG_CONFIRM_WINDOWS_MAX) {
        return false;
    }
    if (cfg->vib_window_size < MFG_VIB_MIN_SAMPLES ||
        cfg->vib_window_size > MFG_VIB_WINDOW_MAX) {
        return false;
    }
    return true;
}

void mfg_state_init(mfg_state_t *state) {
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->magic = MFG_STATE_MAGIC;
}

bool mfg_state_valid(const mfg_state_t *state) {
    if (!state || state->magic != MFG_STATE_MAGIC) return false;
    if (state->head >= MFG_VIB_WINDOW_MAX) return false;
    if (state->count > MFG_VIB_WINDOW_MAX) return false;
    if (state->enter_count > MFG_PENDING_COUNT_MAX ||
        state->exit_count > MFG_PENDING_COUNT_MAX) {
        return false;
    }
    for (unsigned i = 0; i < MFG_VIB_WINDOW_MAX; i++) {
        if (!isfinite(state->samples[i])) return false;
    }
    if (state->has_last_counters) {
        if (!isfinite(state->last_planned_time_s) ||
            !isfinite(state->last_run_time_s) ||
            !isfinite(state->last_total_count) ||
            !isfinite(state->last_good_count)) {
            return false;
        }
        if (state->last_planned_time_s < 0.0 ||
            state->last_run_time_s < 0.0 || state->last_total_count < 0.0 ||
            state->last_good_count < 0.0) {
            return false;
        }
    }
    return true;
}

const char *mfg_maint_alarm_name(mfg_maint_alarm_t alarm) {
    switch (alarm) {
    case MFG_MAINT_NORMAL: return "normal";
    case MFG_MAINT_ALARM: return "alarm";
    case MFG_MAINT_DATA_INVALID: return "data_invalid";
    }
    return "data_invalid";
}

const char *mfg_reason_name(mfg_reason_t reason) {
    switch (reason) {
    case MFG_REASON_OK: return "ok";
    case MFG_REASON_OEE_INCOMPLETE: return "oee_incomplete";
    case MFG_REASON_VIB_WARMUP: return "vib_warmup";
    case MFG_REASON_QUALITY: return "quality_bad";
    case MFG_REASON_STALE: return "stale";
    case MFG_REASON_RANGE: return "range_invalid";
    case MFG_REASON_ROLLBACK: return "counter_rollback";
    case MFG_REASON_CONFIG: return "config_invalid";
    case MFG_REASON_ARG: return "arg_invalid";
    }
    return "arg_invalid";
}

static mfg_decision_t fail_closed(const mfg_state_t *state,
                                  bool keep_state, mfg_reason_t reason) {
    mfg_decision_t d;
    memset(&d, 0, sizeof(d));
    d.availability = -1.0;
    d.performance = -1.0;
    d.quality = -1.0;
    d.oee = -1.0;
    d.vib_rms = -1.0;
    d.vib_kurtosis = -1.0;
    d.vib_crest_factor = -1.0;
    d.maint_alarm = MFG_MAINT_DATA_INVALID;
    d.valid = false;
    d.oee_valid = false;
    d.performance_clamped = false;
    d.reason = reason;
    if (state && keep_state) d.next_state = *state;
    return d;
}

static bool input_finite(const mfg_input_t *in) {
    const double values[7] = {
        in->planned_time_s, in->run_time_s, in->ideal_cycle_s,
        in->total_count,    in->good_count, in->vib_sample,
        in->data_age_s
    };
    for (int i = 0; i < 7; i++) {
        if (!isfinite(values[i])) return false;
    }
    return true;
}

static bool input_in_range(const mfg_config_t *cfg, const mfg_input_t *in) {
    if (in->planned_time_s < 0.0) return false;
    if (in->run_time_s < 0.0) return false;
    if (in->run_time_s > in->planned_time_s) return false;
    if (in->ideal_cycle_s < 0.0) return false;
    if (in->total_count < 0.0) return false;
    if (in->good_count < 0.0) return false;
    if (in->good_count > in->total_count) return false;
    if (in->data_age_s < 0.0) return false;
    if (fabs(in->vib_sample) > cfg->max_abs_sample) return false;
    double sq = in->vib_sample * in->vib_sample;
    if (!isfinite(sq)) return false;
    return true;
}

static bool input_rollback(const mfg_state_t *state, const mfg_input_t *in) {
    if (!state->has_last_counters) return false;
    if (in->planned_time_s < state->last_planned_time_s) return true;
    if (in->run_time_s < state->last_run_time_s) return true;
    if (in->total_count < state->last_total_count) return true;
    if (in->good_count < state->last_good_count) return true;
    return false;
}

/* Compute vibration features over the trailing n samples of the ring.
 * Returns false when the window is too short, has zero energy, or would
 * produce non-finite intermediates (caller fails closed without commit). */
static bool vib_features(const mfg_config_t *cfg, const mfg_state_t *state,
                         double *out_rms, double *out_kurtosis,
                         double *out_crest) {
    unsigned n = state->count < cfg->vib_window_size ? state->count
                                                     : cfg->vib_window_size;
    if (n < MFG_VIB_MIN_SAMPLES) return false;
    double sum = 0.0;
    double sumsq = 0.0;
    double peak = 0.0;
    for (unsigned k = 0; k < n; k++) {
        unsigned idx = (state->head + MFG_VIB_WINDOW_MAX - 1u - k) %
                       MFG_VIB_WINDOW_MAX;
        double v = state->samples[idx];
        sum += v;
        sumsq += v * v;
        double a = fabs(v);
        if (a > peak) peak = a;
    }
    if (!isfinite(sum) || !isfinite(sumsq) || !isfinite(peak)) return false;
    if (!(sumsq > 0.0)) return false;
    double rms = sqrt(sumsq / (double)n);
    double crest = peak / rms;
    if (!isfinite(rms) || !isfinite(crest)) return false;

    double mean = sum / (double)n;
    double m2 = 0.0;
    double m4 = 0.0;
    for (unsigned k = 0; k < n; k++) {
        unsigned idx = (state->head + MFG_VIB_WINDOW_MAX - 1u - k) %
                       MFG_VIB_WINDOW_MAX;
        double d = state->samples[idx] - mean;
        double d2 = d * d;
        double d4 = d2 * d2;
        if (!isfinite(d2) || !isfinite(d4)) return false;
        m2 += d2;
        m4 += d4;
    }
    m2 /= (double)n;
    m4 /= (double)n;
    if (!isfinite(m2) || !isfinite(m4)) return false;
    double kurtosis = -1.0; /* sentinel for degenerate zero-variance window */
    if (m2 > 0.0) {
        kurtosis = m4 / (m2 * m2) - 3.0;
        if (!isfinite(kurtosis)) return false;
    }
    *out_rms = rms;
    *out_kurtosis = kurtosis;
    *out_crest = crest;
    return true;
}

mfg_decision_t mfg_evaluate(const mfg_config_t *cfg, const mfg_state_t *state,
                            const mfg_input_t *input) {
    if (!cfg || !mfg_config_valid(cfg)) {
        bool keep = state && mfg_state_valid(state);
        return fail_closed(state, keep, MFG_REASON_CONFIG);
    }
    if (!state || !mfg_state_valid(state)) {
        return fail_closed(NULL, false, MFG_REASON_ARG);
    }
    if (!input) return fail_closed(state, true, MFG_REASON_ARG);
    if (!input->quality_good) return fail_closed(state, true, MFG_REASON_QUALITY);
    if (!input_finite(input)) return fail_closed(state, true, MFG_REASON_RANGE);
    if (input->data_age_s > cfg->max_age_s) {
        return fail_closed(state, true, MFG_REASON_STALE);
    }
    if (!input_in_range(cfg, input)) {
        return fail_closed(state, true, MFG_REASON_RANGE);
    }
    if (input_rollback(state, input)) {
        return fail_closed(state, true, MFG_REASON_ROLLBACK);
    }

    mfg_state_t next = *state;
    next.samples[next.head] = input->vib_sample;
    next.head = (next.head + 1u) % MFG_VIB_WINDOW_MAX;
    if (next.count < MFG_VIB_WINDOW_MAX) next.count++;
    next.has_last_counters = true;
    next.last_planned_time_s = input->planned_time_s;
    next.last_run_time_s = input->run_time_s;
    next.last_total_count = input->total_count;
    next.last_good_count = input->good_count;

    double rms = 0.0;
    double kurtosis = 0.0;
    double crest = 0.0;
    if (!vib_features(cfg, &next, &rms, &kurtosis, &crest)) {
        /* Insufficient/zero-energy window: keep the sample and counters
         * (so the window can fill) but fail closed for this tick. */
        mfg_decision_t d = fail_closed(&next, true, MFG_REASON_VIB_WARMUP);
        return d;
    }

    /* OEE factors: -1 sentinel on zero denominator; performance clamped. */
    double availability = -1.0;
    double performance = -1.0;
    double quality = -1.0;
    bool performance_clamped = false;
    if (input->planned_time_s > 0.0) {
        availability = input->run_time_s / input->planned_time_s;
        if (!isfinite(availability)) return fail_closed(state, true, MFG_REASON_RANGE);
    }
    if (input->run_time_s > 0.0) {
        double raw = input->ideal_cycle_s * input->total_count /
                     input->run_time_s;
        if (!isfinite(raw) || raw > 1.0) {
            performance = 1.0;
            performance_clamped = true;
        } else {
            performance = raw;
        }
    }
    if (input->total_count > 0.0) {
        quality = input->good_count / input->total_count;
        if (!isfinite(quality)) return fail_closed(state, true, MFG_REASON_RANGE);
    }
    bool oee_valid = availability >= 0.0 && performance >= 0.0 &&
                     quality >= 0.0;
    double oee = -1.0;
    if (oee_valid) {
        oee = availability * performance * quality;
        if (!isfinite(oee)) return fail_closed(state, true, MFG_REASON_RANGE);
    }

    /* Maintenance alarm hysteresis + consecutive-window confirmation. */
    const double release = cfg->maint_low_rms + cfg->maint_hysteresis_band;
    if (!next.alarm_active) {
        next.exit_count = 0;
        if (rms >= cfg->maint_high_rms) {
            if (next.enter_count < cfg->confirm_windows) next.enter_count++;
            if (next.enter_count >= cfg->confirm_windows) {
                next.alarm_active = true;
                next.enter_count = 0;
                next.exit_count = 0;
            }
        } else {
            next.enter_count = 0;
        }
    } else {
        next.enter_count = 0;
        if (rms <= release) {
            if (next.exit_count < cfg->confirm_windows) next.exit_count++;
            if (next.exit_count >= cfg->confirm_windows) {
                next.alarm_active = false;
                next.exit_count = 0;
                next.enter_count = 0;
            }
        } else {
            next.exit_count = 0;
        }
    }

    mfg_decision_t d;
    memset(&d, 0, sizeof(d));
    d.availability = availability;
    d.performance = performance;
    d.quality = quality;
    d.oee = oee;
    d.vib_rms = rms;
    d.vib_kurtosis = kurtosis;
    d.vib_crest_factor = crest;
    d.maint_alarm = next.alarm_active ? MFG_MAINT_ALARM : MFG_MAINT_NORMAL;
    d.valid = true;
    d.oee_valid = oee_valid;
    d.performance_clamped = performance_clamped;
    d.reason = oee_valid ? MFG_REASON_OK : MFG_REASON_OEE_INCOMPLETE;
    d.next_state = next;
    return d;
}
