/* mfg-oee-vibration-pack seed: manufacturing OEE + vibration predictive
 * maintenance pure decision core.
 *
 * OEE (cumulative snapshot basis, see README):
 *   availability = RUN_TIME_S / PLANNED_TIME_S
 *   performance  = IDEAL_CYCLE_S * TOTAL_COUNT / RUN_TIME_S  (clamped <= 1)
 *   quality      = GOOD_COUNT / TOTAL_COUNT
 *   oee          = availability * performance * quality
 * Any zero denominator yields sentinel -1 for that factor (never divide by
 * zero, never NaN); oee is -1 unless all three factors are defined.
 *
 * Vibration features over a caller-allocated ring window (max 256 samples,
 * configured length 4..256, default 4):
 *   rms          = sqrt(mean(x^2))
 *   kurtosis     = excess kurtosis (population 4th central moment / m2^2 - 3;
 *                  Gaussian 0, sine -1.5, undefined -1 when variance is 0)
 *   crest_factor = max|x| / rms
 *
 * Maintenance alarm: high RMS entry threshold + release threshold
 * (maint_low_rms + maint_hysteresis_band), both confirmed for
 * confirm_windows consecutive valid windows. Invalid data fails closed:
 * alarm state (and pending confirmation counters) are preserved, outputs
 * are sentinel -1 / DATA_INVALID and the ring window is not polluted.
 *
 * Pure C11: no heap, no clock, no IO, no writable globals. State lives in
 * the caller-owned mfg_state_t; mfg_state_init() must be called first.
 */
#ifndef MFG_OEE_VIBRATION_H
#define MFG_OEE_VIBRATION_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MFG_VIB_WINDOW_MAX 256u
#define MFG_VIB_MIN_SAMPLES 4u

typedef enum {
    MFG_MAINT_NORMAL = 0,
    MFG_MAINT_ALARM = 1,
    MFG_MAINT_DATA_INVALID = 2
} mfg_maint_alarm_t;

typedef enum {
    MFG_REASON_OK = 0,
    MFG_REASON_OEE_INCOMPLETE = 1, /* valid tick, >=1 factor denominator 0 */
    MFG_REASON_VIB_WARMUP = 2,     /* valid inputs, window < 4 or all-zero rms */
    MFG_REASON_QUALITY = 3,        /* quality_good false / host read failed */
    MFG_REASON_STALE = 4,          /* data_age_s > max_age_s */
    MFG_REASON_RANGE = 5,          /* NaN/Inf/negative/out of range/inconsistent */
    MFG_REASON_ROLLBACK = 6,       /* cumulative counter went backwards */
    MFG_REASON_CONFIG = 7,         /* NULL or invalid config */
    MFG_REASON_ARG = 8             /* NULL/uninitialised state or NULL input */
} mfg_reason_t;

typedef struct {
    double maint_high_rms;        /* alarm entry threshold (inclusive >=) */
    double maint_low_rms;         /* base release threshold (>= 0) */
    double maint_hysteresis_band; /* release = low + band; high > low + band */
    unsigned confirm_windows;     /* consecutive windows to enter/exit */
    unsigned vib_window_size;     /* 4..MFG_VIB_WINDOW_MAX */
    double max_abs_sample;        /* > 0, per-sample bound */
    double max_age_s;             /* > 0 */
} mfg_config_t;

typedef struct {
    double planned_time_s; /* cumulative planned production time */
    double run_time_s;     /* cumulative run time */
    double ideal_cycle_s;  /* ideal cycle time per unit */
    double total_count;    /* cumulative total count */
    double good_count;     /* cumulative good count */
    double vib_sample;     /* this tick's vibration sample */
    double data_age_s;     /* sample age */
    bool quality_good;     /* false when any host read failed / bad quality */
} mfg_input_t;

typedef struct {
    uint32_t magic;
    double samples[MFG_VIB_WINDOW_MAX];
    unsigned head;  /* next write index */
    unsigned count; /* stored samples, 0..MFG_VIB_WINDOW_MAX */
    bool alarm_active;
    unsigned enter_count;
    unsigned exit_count;
    bool has_last_counters;
    double last_planned_time_s;
    double last_run_time_s;
    double last_total_count;
    double last_good_count;
} mfg_state_t;

typedef struct {
    double availability;     /* -1 when planned_time_s == 0 or invalid */
    double performance;      /* -1 when run_time_s == 0 or invalid; clamped */
    double quality;          /* -1 when total_count == 0 or invalid */
    double oee;              /* -1 when any factor is -1 or invalid */
    double vib_rms;          /* -1 when invalid / insufficient window */
    double vib_kurtosis;     /* excess kurtosis, -1 undefined / invalid */
    double vib_crest_factor; /* -1 when invalid / undefined */
    mfg_maint_alarm_t maint_alarm;
    bool valid;               /* inputs valid and features computable */
    bool oee_valid;           /* all three OEE factors defined */
    bool performance_clamped; /* raw performance exceeded 1 and was clamped */
    mfg_reason_t reason;
    mfg_state_t next_state;
} mfg_decision_t;

/* Seed defaults: high 5.0, low 1.0, band 1.0 (release 2.0), 2 windows,
 * window size 4, max |sample| 1000, max age 60 s. Retune per machine. */
extern const mfg_config_t mfg_default_config;

bool mfg_config_valid(const mfg_config_t *cfg);
void mfg_state_init(mfg_state_t *state);
bool mfg_state_valid(const mfg_state_t *state);
const char *mfg_maint_alarm_name(mfg_maint_alarm_t alarm);
const char *mfg_reason_name(mfg_reason_t reason);

/* One decision tick. Pure: same (cfg, state, input) -> same decision.
 * Valid inputs commit the vibration sample and cumulative counters into
 * next_state; fail-closed inputs leave next_state identical to state (or a
 * zeroed state when state itself is NULL/uninitialised). */
mfg_decision_t mfg_evaluate(const mfg_config_t *cfg, const mfg_state_t *state,
                            const mfg_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* MFG_OEE_VIBRATION_H */
