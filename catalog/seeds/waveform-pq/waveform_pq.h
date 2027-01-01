/* waveform-pq seed: pure waveform / power-quality analysis core.
 *
 * No SDK, no heap, no file, no locks, no globals (state is caller-owned and
 * statically allocatable).  The .eapp shell (waveform_pq_app.c) feeds frames
 * pulled from the host stream and publishes compressed features.
 *
 * Sampling and numeric design (see README.md for the full rationale):
 *   fs = 12800 SPS, window N = 1024 samples (80 ms = 4 cycles at 50 Hz,
 *   FFT bin = 12.5 Hz), 6 channels Va,Vb,Vc,Ia,Ib,Ic.
 *   Samples are stored as float (ring buffer), all accumulation, FFT/DFT and
 *   phase math run in double: 220 Vrms / 5 Arms signals need > 80 dB dynamic
 *   range for harmonic THD down to ~0.1 %, and phase accuracy of 1-2 degrees
 *   needs double-precision rotation recurrences over 1024 points.
 *
 * Static memory (inside wpq_state_t, sizeof asserted <= 128 KiB by the
 * _Static_assert below):
 *   capture/analysis ring  6 x 4096 float      = 96 KiB
 *   FFT/DFT workspace      re, im 1024 double  = 16 KiB (reused per channel)
 *   Hann table             1024 float          =  4 KiB (precomputed at init)
 *   config, counters, event/capture metadata   <  1 KiB
 *   (features struct is caller-owned, not stored in state)
 *
 * Time conventions:
 *   n is the sample index inside the window (0 = window start), t = n / fs.
 *   A channel is modelled as x[n] = dc + sum_h A_h * sqrt(2) *
 *   cos(2*pi*h*f1*t + phi_h); reported phases phi_h are in degrees relative
 *   to the window start, in (-180, 180].
 *
 * Window quality policy:
 *   A sequence discontinuity (seq jump, or seq <= last_seq) counts the
 *   missing frames in drop_frames and marks the affected analysis window
 *   invalid (features.valid = false, quality_flags has WPQ_QUALITY_WINDOW_GAP,
 *   all feature values zeroed: no fake features or events are produced).
 *   Non-finite frames are rejected before touching state: counted in
 *   rejected_frames, sequence number consumed (so a single bad frame does not
 *   poison the following window), and the frame is not stored.
 *
 * Zero-signal policy:
 *   If the windowed AC energy of all voltage channels is below the
 *   fundamental floor, f1_valid = false, WPQ_QUALITY_NO_FUNDAMENTAL is set,
 *   every thd_pct is 0 and thd_valid/fundamental_valid are false.
 */
#ifndef WAVEFORM_PQ_H
#define WAVEFORM_PQ_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WPQ_CHANNELS 6
#define WPQ_N 1024
#define WPQ_HARMONICS 50
#define WPQ_RING_FRAMES 4096
#define WPQ_HALF_CYCLE_SAMPLES 128
#define WPQ_CYCLE_SAMPLES 256
#define WPQ_CAPTURE_PRE_FRAMES 1024
#define WPQ_CAPTURE_POST_FRAMES 2048
#define WPQ_DETAIL_MAX 128

enum {
    WPQ_CH_VA = 0,
    WPQ_CH_VB = 1,
    WPQ_CH_VC = 2,
    WPQ_CH_IA = 3,
    WPQ_CH_IB = 4,
    WPQ_CH_IC = 5
};

#define WPQ_QUALITY_OK 0u
#define WPQ_QUALITY_WINDOW_GAP (1u << 0)
#define WPQ_QUALITY_NO_FUNDAMENTAL (1u << 1)
#define WPQ_QUALITY_FREQ_OUT_OF_RANGE (1u << 2)

typedef enum {
    WPQ_EVENT_NONE = 0,
    WPQ_EVENT_SAG = 1,
    WPQ_EVENT_SWELL = 2,
    WPQ_EVENT_INTERRUPTION = 3
} wpq_event_type_t;

typedef enum {
    WPQ_DURATION_INSTANTANEOUS = 0,
    WPQ_DURATION_MOMENTARY = 1,
    WPQ_DURATION_TEMPORARY = 2,
    WPQ_DURATION_SUSTAINED = 3
} wpq_duration_category_t;

typedef struct {
    double fs;               /* 12800 SPS */
    double f_nominal;        /* 50 Hz */
    double f_min;            /* clamp low, 45 Hz */
    double f_max;            /* clamp high, 55 Hz */
    double v_nominal_rms;    /* 220 Vrms */
    double i_nominal_rms;    /* 5 Arms */
    double sag_start_pu;     /* 0.9   (0.1 <= pu < 0.9 enters sag) */
    double sag_recover_pu;   /* 0.92  (sag exits at pu >= 0.92) */
    double swell_start_pu;   /* 1.1   (pu > 1.1 enters swell) */
    double swell_recover_pu; /* 1.08  (swell exits at pu <= 1.08) */
    double interruption_pu;  /* 0.1   (pu < 0.1 enters interruption) */
} wpq_config_t;

typedef struct {
    float dc;                /* raw window mean (V or A) */
    float rms;               /* raw window RMS including DC (V or A) */
    float fund_mag_rms;      /* fundamental RMS amplitude */
    float fund_phase_deg;    /* phase at window start, degrees */
    float thd_pct;           /* 100 * sqrt(sum h=2..50 mag^2) / fund */
    float harm_mag_rms[WPQ_HARMONICS + 1];   /* index 1..50, [0] unused */
    float harm_pct[WPQ_HARMONICS + 1];       /* 100 * mag_h / mag_1 */
    float harm_phase_deg[WPQ_HARMONICS + 1]; /* degrees, relative to start */
    bool fundamental_valid;  /* fund_mag_rms above channel floor */
    bool thd_valid;          /* false when there is no usable fundamental */
} wpq_channel_features_t;

typedef struct {
    bool valid;              /* false when window contains a seq gap */
    uint32_t quality_flags;  /* WPQ_QUALITY_* bitmask */
    uint64_t end_seq;        /* seq of the last frame in the window */
    uint32_t window_index;   /* 1-based count of completed push windows */
    double f1_hz;            /* tracked fundamental frequency, Hz */
    bool f1_valid;
    bool f1_out_of_range;    /* estimate hit f_min/f_max clamp */
    wpq_channel_features_t ch[WPQ_CHANNELS];
    /* Symmetrical components of the fundamental (RMS phasors, a = e^j120):
     *   Z0 = (Za + Zb + Zc)/3
     *   Z1 = (Za + a*Zb + a^2*Zc)/3
     *   Z2 = (Za + a^2*Zb + a*Zc)/3
     * unbalance = |Z2|/|Z1|*100 %, zero_seq = |Z0|/|Z1|*100 %. */
    double unbalance_v_pct;
    double zero_seq_v_pct;
    double unbalance_i_pct;
    double zero_seq_i_pct;
    double seq_v0_rms;
    double seq_v1_rms;
    double seq_v2_rms;
    double seq_i0_rms;
    double seq_i1_rms;
    double seq_i2_rms;
    bool unbalance_v_valid;
    bool unbalance_i_valid;
} wpq_features_t;

typedef struct {
    wpq_event_type_t type;
    int worst_phase;         /* 0 = A/Va, 1 = B/Vb, 2 = C/Vc */
    double extreme_pu;       /* min pu for sag/interruption, max for swell */
    uint64_t start_frame_seq;
    uint64_t end_frame_seq;
    uint64_t duration_frames;
    double duration_ms;
    double duration_cycles;
    wpq_duration_category_t category;
    bool quality_invalid;    /* seq gap inside the event RMS history */
    bool capture_armed;      /* fault capture was triggered for this event */
    bool transient;          /* < 0.5 cycle: flagged, not reported */
    bool active;
} wpq_event_t;

typedef enum {
    WPQ_PHASE_NORMAL = 0,
    WPQ_PHASE_SAG = 1,
    WPQ_PHASE_SWELL = 2,
    WPQ_PHASE_INTERRUPTION = 3
} wpq_phase_state_t;

typedef struct {
    wpq_config_t cfg;
    float hann[WPQ_N];
    double hann_sum;
    float ring[WPQ_CHANNELS][WPQ_RING_FRAMES];
    double re[WPQ_N];
    double im[WPQ_N];
    uint64_t frame_count;      /* accepted frames */
    uint64_t last_seq;
    bool have_last_seq;
    uint64_t drop_frames;
    uint64_t rejected_frames;
    uint64_t last_gap_index;   /* accepted-frame index of first frame after gap */
    bool have_gap;
    uint32_t window_count;
    wpq_phase_state_t phase_state[3];
    bool event_active;
    wpq_event_t active_event;
    double min_pu[3];
    double max_pu[3];
    wpq_event_t last_event;
    bool have_last_event;
    uint64_t event_count;
    uint64_t transient_count;
    bool capture_armed;
    bool capture_ready;
    uint64_t capture_trigger_index; /* 0-based accepted-frame index */
    uint64_t capture_trigger_seq;
} wpq_state_t;

_Static_assert(sizeof(wpq_state_t) <= 128u * 1024u,
               "wpq_state_t exceeds the 128 KiB static budget");

#define WPQ_PUSH_REJECTED (-1)
#define WPQ_PUSH_WINDOW 1
#define WPQ_PUSH_EVENT 2

extern const wpq_config_t wpq_default_config;

/* Initialise state with cfg (NULL selects wpq_default_config).
 * Returns 0 on success, -1 when st is NULL or cfg has a non-finite or
 * non-positive fs / v_nominal_rms / f_nominal; on rejection st is zeroed
 * and no config is loaded. */
int wpq_init(wpq_state_t *st, const wpq_config_t *cfg);
/* Reset all streaming/event/capture state; keeps cfg and Hann table. */
void wpq_reset(wpq_state_t *st);

/* Push one 6-channel frame with sequence number seq (Va..Ic order).
 * Returns -1 when the frame is rejected (non-finite), otherwise a bitmask of
 * WPQ_PUSH_WINDOW (features filled, valid flag tells quality) and
 * WPQ_PUSH_EVENT (completed_event filled for a non-transient event). */
int wpq_push(wpq_state_t *st, uint64_t seq, const float samples[WPQ_CHANNELS],
             wpq_features_t *features, wpq_event_t *completed_event);

/* Explicitly analyse the latest WPQ_N accepted frames.  Returns 1 when
 * features were filled, 0 when fewer than WPQ_N frames exist. */
int wpq_analyze(wpq_state_t *st, wpq_features_t *out);

bool wpq_active_event(const wpq_state_t *st, wpq_event_t *out);
bool wpq_last_event(const wpq_state_t *st, wpq_event_t *out);
uint64_t wpq_event_count(const wpq_state_t *st);
uint64_t wpq_drop_frames(const wpq_state_t *st);
uint64_t wpq_rejected_frames(const wpq_state_t *st);

bool wpq_capture_ready(const wpq_state_t *st);
bool wpq_capture_armed(const wpq_state_t *st);
uint64_t wpq_capture_trigger_seq(const wpq_state_t *st);
/* Read one captured raw sample by channel and signed frame offset relative to
 * the trigger frame (-PRE..+POST, i.e. -1024..+2048, 3073 frames total).
 * Returns 0 on success, -1 when the sample is not retained (no capture, out
 * of range, not yet received, or already overwritten by newer ring frames). */
int wpq_capture_get(const wpq_state_t *st, int channel, int64_t offset_frames,
                    float *out);

const char *wpq_event_type_name(wpq_event_type_t type);
const char *wpq_duration_category_name(wpq_duration_category_t category);
/* Bounded, truncation-safe key=value formatters; always NUL-terminate when
 * cap > 0 and return the number of bytes written (excluding NUL). */
size_t wpq_format_summary(const wpq_features_t *f, char *buf, size_t cap);
size_t wpq_format_event_detail(const wpq_event_t *ev, int capture_armed,
                               char *buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* WAVEFORM_PQ_H */
