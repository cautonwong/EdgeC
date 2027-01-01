/* carbon-metering-pack seed: pure energy-metering / carbon-accounting core.
 *
 * No SDK, no heap, no file, no locks, no writable globals: all state is
 * caller-owned (statically allocatable).  The .eapp shell
 * (carbon_metering_app.c) reads synthetic meter points through the host
 * SDK, feeds them to this core, and publishes the accumulated totals plus
 * queued JSON reports over a hand-rolled MQTT 3.1.1 QoS0 connection.
 *
 * Emission factors are CONFIGURATION PLACEHOLDERS (see cm_default_config):
 * 0.5 kg/kWh, 0.25 kg/m3 (water), 2.0 kg/m3 (gas), 50.0 kg/GJ (heat) are
 * NOT current official factors.  Before deployment replace them with the
 * latest official grid/water/gas/heat emission factors for the site; the
 * JSON payload always tags factor_source="placeholder-config".
 *
 * Accounting model:
 *   - Up to 8 channels, each enabled/disabled with a kind
 *     (ELEC kWh / WATER m3 / GAS m3 / HEAT GJ), a kg-per-unit factor and a
 *     per-sample maximum plausible delta (meter rollback / jump guard).
 *   - First good sample per channel establishes a baseline (no delta).
 *   - Each accepted delta is attributed to the TOU bucket of the local hour
 *     derived from ts_ms + tz_offset_min (a configurable 24-hour table);
 *     the interval end belongs to the bucket containing the sample time
 *     (see README for the boundary approximation and sampling guidance).
 *   - Per-kind x TOU totals, per-kind totals, per-channel cumulative
 *     increment and total carbon (sum delta*factor, double) are kept.
 *   - Fail-closed negative paths never touch the baseline or totals:
 *       bad data (bad quality, non-finite/negative reading, out-of-range or
 *       disabled channel) -> rejected_bad++,
 *       clock rollback (ts_ms <= last accepted ts for that channel) ->
 *       rejected_clock++,
 *       meter jump (delta < 0 or delta > max_delta_per_sample) ->
 *       rejected_jump++ (the baseline stays at the last accepted reading so
 *       the next plausible sample is compared against it and recovers).
 *
 * Report queue:
 *   Fixed 16-entry FIFO.  cm_make_report() snapshots the totals into a new
 *   report (seq starts at 1, strictly increasing), enqueues it, and when the
 *   queue is full drops the oldest report and increments dropped_reports
 *   (carried by this and later reports).  cm_queue_peek() inspects the head
 *   without popping; cm_queue_pop() is called only after a successful send,
 *   so the transport glue is at-least-once on host retry (QoS0 has no broker
 *   acknowledgement; see README).
 */
#ifndef CARBON_METERING_H
#define CARBON_METERING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CM_CHANNELS 8
#define CM_TOU_HOURS 24
#define CM_REPORT_QUEUE_CAP 16
#define CM_DEFAULT_TZ_OFFSET_MIN 480
#define CM_FACTOR_SOURCE "placeholder-config"

typedef enum {
    CM_KIND_ELEC = 0, /* kWh */
    CM_KIND_WATER = 1, /* m3  */
    CM_KIND_GAS = 2, /* m3  */
    CM_KIND_HEAT = 3 /* GJ  */
} cm_kind_t;

#define CM_KIND_COUNT 4

typedef enum {
    CM_TOU_VALLEY = 0,
    CM_TOU_FLAT = 1,
    CM_TOU_PEAK = 2
} cm_tou_class_t;

typedef struct {
    bool enabled;
    cm_kind_t kind;
    /* PLACEHOLDER kg CO2e per unit (kWh / m3 / GJ); replace with the
     * latest official factor before deployment. */
    double factor_kg_per_unit;
    /* Reject deltas outside [0, max_delta_per_sample] (meter span/sampling). */
    double max_delta_per_sample;
} cm_channel_config_t;

typedef struct {
    cm_channel_config_t channel[CM_CHANNELS];
    int tz_offset_min; /* local offset from UTC, [-720, 840] minutes */
    /* Configurable 24-hour TOU table: local hour -> bucket. */
    cm_tou_class_t tou[CM_TOU_HOURS];
} cm_config_t;

typedef struct {
    uint64_t seq; /* 1-based, monotonic per generated report */
    uint64_t ts_ms; /* generation timestamp passed to cm_make_report */
    double elec_peak_kwh;
    double elec_flat_kwh;
    double elec_valley_kwh;
    double elec_total_kwh;
    double water_m3;
    double gas_m3;
    double heat_gj;
    double carbon_kg_total;
    uint64_t dropped_reports;
    uint64_t rejected_jump;
    uint64_t rejected_clock;
    uint64_t rejected_bad;
    int queued; /* queue depth including this report at generation time */
} cm_report_t;

typedef struct {
    bool has_baseline;
    bool has_ts;
    double baseline_reading;
    double cumulative_increment;
    uint64_t last_ts_ms;
} cm_channel_state_t;

typedef struct {
    bool valid; /* false after a failed cm_init; sample/report reject */
    cm_config_t cfg;
    cm_channel_state_t channel[CM_CHANNELS];
    double kind_tou_total[CM_KIND_COUNT][3];
    double kind_total[CM_KIND_COUNT];
    double carbon_kg_total;
    uint64_t rejected_jump;
    uint64_t rejected_clock;
    uint64_t rejected_bad;
    uint64_t seq;
    uint64_t dropped_reports;
    cm_report_t queue[CM_REPORT_QUEUE_CAP];
    int q_head;
    int q_count;
} cm_state_t;

_Static_assert(sizeof(cm_state_t) <= 16u * 1024u,
               "cm_state_t exceeds the 16 KiB static budget");

/* Example configuration (synthetic channels, placeholder factors).  Sites
 * must retune channels, factors, TOU hours and max_delta to their meter
 * points, local tariff table, latest official emission factors and meter
 * span/sampling period before deployment. */
extern const cm_config_t cm_default_config;

typedef enum {
    CM_INIT_OK = 0,
    CM_INIT_ERR_STATE = -1,
    CM_INIT_ERR_TZ = -2,
    CM_INIT_ERR_TOU = -3,
    CM_INIT_ERR_CHANNEL = -4,
    CM_INIT_ERR_NO_ENABLED = -5
} cm_init_status_t;

typedef enum {
    CM_SAMPLE_ERR_INVALID = -1, /* state not initialised / init failed */
    CM_SAMPLE_BASELINE = 0, /* first good sample: baseline only */
    CM_SAMPLE_ACCEPTED = 1, /* delta attributed to TOU bucket */
    CM_SAMPLE_REJECTED_BAD = 2, /* bad quality / non-finite / neg / bad ch */
    CM_SAMPLE_REJECTED_JUMP = 3, /* delta < 0 or delta > max_delta */
    CM_SAMPLE_REJECTED_CLOCK = 4 /* ts_ms <= last accepted ts */
} cm_sample_status_t;

/* Validate cfg (NULL selects cm_default_config) and initialise state.
 * Any invalid configuration fails closed: state is left invalid and all
 * later cm_sample()/cm_make_report()/queue calls are rejected. */
cm_init_status_t cm_init(cm_state_t *st, const cm_config_t *cfg);

/* Feed one cumulative meter reading for channel at ts_ms.
 * On accepted/baseline samples updates the baseline and timestamp; on every
 * rejection path the baseline, timestamp and totals are untouched and the
 * matching rejected_* counter increments (except CM_SAMPLE_ERR_INVALID,
 * which rejects without touching an uninitialised state). */
cm_sample_status_t cm_sample(cm_state_t *st, int channel,
                             double cumulative_reading, uint64_t ts_ms,
                             bool quality_good);

/* Snapshot totals/counters into a new report (seq = ++seq), enqueue it,
 * dropping the oldest report when the 16-entry queue is full.  If out is
 * non-NULL the generated report is copied there.  Returns 0 or -1 when the
 * state is invalid / st is NULL. */
int cm_make_report(cm_state_t *st, uint64_t ts_ms, cm_report_t *out);

/* FIFO access: peek copies the head without popping; pop removes it.
 * Both return 0 on success and -1 on an empty queue / invalid state. */
int cm_queue_peek(const cm_state_t *st, cm_report_t *out);
int cm_queue_pop(cm_state_t *st);
int cm_queue_depth(const cm_state_t *st);

double cm_kind_total(const cm_state_t *st, cm_kind_t kind);
double cm_kind_tou_total(const cm_state_t *st, cm_kind_t kind,
                         cm_tou_class_t bucket);
double cm_carbon_total(const cm_state_t *st);
uint64_t cm_dropped_reports(const cm_state_t *st);
uint64_t cm_rejected_jump_total(const cm_state_t *st);
uint64_t cm_rejected_clock_total(const cm_state_t *st);
uint64_t cm_rejected_bad_total(const cm_state_t *st);
uint64_t cm_latest_seq(const cm_state_t *st);

/* Bounded JSON serialisation of one report.  Numbers are formatted %.4f.
 * Returns the JSON length, or -1 when buf is NULL/cap is 0 or the buffer is
 * too small (never silently truncates; buf is untouched on -1). */
int cm_report_json(const cm_report_t *report, char *buf, size_t cap);

const char *cm_kind_name(cm_kind_t kind);
const char *cm_tou_name(cm_tou_class_t bucket);
const char *cm_sample_status_name(cm_sample_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* CARBON_METERING_H */
