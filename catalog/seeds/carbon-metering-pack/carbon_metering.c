/* carbon-metering-pack pure core.  Contract and accounting rules are in
 * carbon_metering.h; emission factors in cm_default_config are synthetic
 * PLACEHOLDERS, not official current values. */
#include "carbon_metering.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

const cm_config_t cm_default_config = {
    .channel = {
        {true, CM_KIND_ELEC, 0.5, 1000.0},  /* ch0 ELEC1, PLACEHOLDER factor */
        {true, CM_KIND_ELEC, 0.5, 1000.0},  /* ch1 ELEC2, PLACEHOLDER factor */
        {true, CM_KIND_WATER, 0.25, 100.0}, /* ch2 WATER, PLACEHOLDER factor */
        {true, CM_KIND_GAS, 2.0, 100.0},    /* ch3 GAS,   PLACEHOLDER factor */
        {true, CM_KIND_HEAT, 50.0, 10.0},   /* ch4 HEAT,  PLACEHOLDER factor */
        {false, CM_KIND_ELEC, 0.0, 0.0},
        {false, CM_KIND_ELEC, 0.0, 0.0},
        {false, CM_KIND_ELEC, 0.0, 0.0},
    },
    .tz_offset_min = CM_DEFAULT_TZ_OFFSET_MIN,
    /* Example TOU shape: valley 00-06, flat 07-09 / 12-17 / 21-23,
     * peak 10-11 / 18-20.  Sites MUST retune to their local tariff. */
    .tou = {
        CM_TOU_VALLEY, CM_TOU_VALLEY, CM_TOU_VALLEY, CM_TOU_VALLEY,
        CM_TOU_VALLEY, CM_TOU_VALLEY, CM_TOU_VALLEY, /* hours 0..6  */
        CM_TOU_FLAT, CM_TOU_FLAT, CM_TOU_FLAT,       /* hours 7..9  */
        CM_TOU_PEAK, CM_TOU_PEAK,                   /* hours 10..11 */
        CM_TOU_FLAT, CM_TOU_FLAT, CM_TOU_FLAT,
        CM_TOU_FLAT, CM_TOU_FLAT, CM_TOU_FLAT,      /* hours 12..17 */
        CM_TOU_PEAK, CM_TOU_PEAK, CM_TOU_PEAK,      /* hours 18..20 */
        CM_TOU_FLAT, CM_TOU_FLAT, CM_TOU_FLAT,      /* hours 21..23 */
    },
};

const char *cm_kind_name(cm_kind_t kind) {
    switch (kind) {
    case CM_KIND_ELEC:
        return "elec";
    case CM_KIND_WATER:
        return "water";
    case CM_KIND_GAS:
        return "gas";
    case CM_KIND_HEAT:
        return "heat";
    }
    return "unknown";
}

const char *cm_tou_name(cm_tou_class_t bucket) {
    switch (bucket) {
    case CM_TOU_VALLEY:
        return "valley";
    case CM_TOU_FLAT:
        return "flat";
    case CM_TOU_PEAK:
        return "peak";
    }
    return "unknown";
}

const char *cm_sample_status_name(cm_sample_status_t status) {
    switch (status) {
    case CM_SAMPLE_ERR_INVALID:
        return "invalid_state";
    case CM_SAMPLE_BASELINE:
        return "baseline";
    case CM_SAMPLE_ACCEPTED:
        return "accepted";
    case CM_SAMPLE_REJECTED_BAD:
        return "rejected_bad";
    case CM_SAMPLE_REJECTED_JUMP:
        return "rejected_jump";
    case CM_SAMPLE_REJECTED_CLOCK:
        return "rejected_clock";
    }
    return "unknown";
}

cm_init_status_t cm_init(cm_state_t *st, const cm_config_t *cfg) {
    if (!st) return CM_INIT_ERR_STATE;
    /* Fail closed first: a failed init must never leave a usable state. */
    memset(st, 0, sizeof(*st));
    st->valid = false;
    const cm_config_t *c = cfg ? cfg : &cm_default_config;

    if (c->tz_offset_min < -720 || c->tz_offset_min > 840) {
        return CM_INIT_ERR_TZ;
    }
    for (int h = 0; h < CM_TOU_HOURS; h++) {
        int bucket = (int)c->tou[h];
        if (bucket < (int)CM_TOU_VALLEY || bucket > (int)CM_TOU_PEAK) {
            return CM_INIT_ERR_TOU;
        }
    }
    int enabled = 0;
    for (int ch = 0; ch < CM_CHANNELS; ch++) {
        const cm_channel_config_t *cc = &c->channel[ch];
        if (!cc->enabled) continue;
        enabled++;
        int kind = (int)cc->kind;
        if (kind < 0 || kind >= CM_KIND_COUNT) {
            return CM_INIT_ERR_CHANNEL;
        }
        if (!isfinite(cc->factor_kg_per_unit) ||
            !(cc->factor_kg_per_unit > 0.0)) {
            return CM_INIT_ERR_CHANNEL;
        }
        if (!isfinite(cc->max_delta_per_sample) ||
            !(cc->max_delta_per_sample > 0.0)) {
            return CM_INIT_ERR_CHANNEL;
        }
    }
    if (enabled == 0) return CM_INIT_ERR_NO_ENABLED;

    st->cfg = *c;
    st->valid = true;
    return CM_INIT_OK;
}

/* Local-hour TOU bucket for a sample timestamp.  Minute floor is enough
 * because TOU bucket boundaries are on whole hours; modulo 1440 keeps the
 * day wrap well-defined for negative local epochs too. */
static int cm_tou_bucket(const cm_config_t *cfg, uint64_t ts_ms) {
    int64_t local_min =
        (int64_t)(ts_ms / 60000ULL) + (int64_t)cfg->tz_offset_min;
    int64_t mod = local_min % 1440;
    if (mod < 0) mod += 1440;
    int hour = (int)(mod / 60);
    return (int)cfg->tou[hour];
}

cm_sample_status_t cm_sample(cm_state_t *st, int channel,
                             double cumulative_reading, uint64_t ts_ms,
                             bool quality_good) {
    if (!st || !st->valid) return CM_SAMPLE_ERR_INVALID;

    if (channel < 0 || channel >= CM_CHANNELS ||
        !st->cfg.channel[channel].enabled) {
        st->rejected_bad++;
        return CM_SAMPLE_REJECTED_BAD;
    }
    if (!quality_good || !isfinite(cumulative_reading) ||
        cumulative_reading < 0.0) {
        st->rejected_bad++;
        return CM_SAMPLE_REJECTED_BAD;
    }

    const cm_config_t *cfg = &st->cfg;
    cm_channel_state_t *ch = &st->channel[channel];
    /* Clock rollback / duplicate timestamp is rejected before the baseline
     * logic but after the bad-data check, so a bad sample never advances time. */
    if (ch->has_ts && ts_ms <= ch->last_ts_ms) {
        st->rejected_clock++;
        return CM_SAMPLE_REJECTED_CLOCK;
    }
    if (!ch->has_baseline) {
        ch->baseline_reading = cumulative_reading;
        ch->last_ts_ms = ts_ms;
        ch->has_baseline = true;
        ch->has_ts = true;
        return CM_SAMPLE_BASELINE;
    }

    double delta = cumulative_reading - ch->baseline_reading;
    const cm_channel_config_t *cc = &cfg->channel[channel];
    if (!(delta >= 0.0) || delta > cc->max_delta_per_sample) {
        /* Meter rollback / swap / implausible jump: keep the old baseline
         * and timestamp so a later plausible sample recovers from them. */
        st->rejected_jump++;
        return CM_SAMPLE_REJECTED_JUMP;
    }

    int kind = (int)cc->kind;
    int bucket = cm_tou_bucket(cfg, ts_ms);
    st->kind_tou_total[kind][bucket] += delta;
    st->kind_total[kind] += delta;
    st->carbon_kg_total += delta * cc->factor_kg_per_unit;
    ch->cumulative_increment += delta;
    ch->baseline_reading = cumulative_reading;
    ch->last_ts_ms = ts_ms;
    ch->has_ts = true;
    return CM_SAMPLE_ACCEPTED;
}

int cm_make_report(cm_state_t *st, uint64_t ts_ms, cm_report_t *out) {
    if (!st || !st->valid) return -1;
    if (st->q_count >= CM_REPORT_QUEUE_CAP) {
        /* Drop the oldest report; the counter rides on this and later ones. */
        st->q_head = (st->q_head + 1) % CM_REPORT_QUEUE_CAP;
        st->q_count--;
        st->dropped_reports++;
    }
    cm_report_t r;
    memset(&r, 0, sizeof(r));
    r.seq = ++st->seq;
    r.ts_ms = ts_ms;
    r.elec_peak_kwh = st->kind_tou_total[CM_KIND_ELEC][CM_TOU_PEAK];
    r.elec_flat_kwh = st->kind_tou_total[CM_KIND_ELEC][CM_TOU_FLAT];
    r.elec_valley_kwh = st->kind_tou_total[CM_KIND_ELEC][CM_TOU_VALLEY];
    r.elec_total_kwh = st->kind_total[CM_KIND_ELEC];
    r.water_m3 = st->kind_total[CM_KIND_WATER];
    r.gas_m3 = st->kind_total[CM_KIND_GAS];
    r.heat_gj = st->kind_total[CM_KIND_HEAT];
    r.carbon_kg_total = st->carbon_kg_total;
    r.dropped_reports = st->dropped_reports;
    r.rejected_jump = st->rejected_jump;
    r.rejected_clock = st->rejected_clock;
    r.rejected_bad = st->rejected_bad;
    int idx = (st->q_head + st->q_count) % CM_REPORT_QUEUE_CAP;
    st->q_count++;
    r.queued = st->q_count;
    st->queue[idx] = r;
    if (out) *out = r;
    return 0;
}

int cm_queue_peek(const cm_state_t *st, cm_report_t *out) {
    if (!st || !st->valid || st->q_count <= 0) return -1;
    if (out) *out = st->queue[st->q_head];
    return 0;
}

int cm_queue_pop(cm_state_t *st) {
    if (!st || !st->valid || st->q_count <= 0) return -1;
    st->q_head = (st->q_head + 1) % CM_REPORT_QUEUE_CAP;
    st->q_count--;
    return 0;
}

int cm_queue_depth(const cm_state_t *st) {
    if (!st) return 0;
    return st->q_count;
}

double cm_kind_total(const cm_state_t *st, cm_kind_t kind) {
    if (!st) return 0.0;
    int k = (int)kind;
    if (k < 0 || k >= CM_KIND_COUNT) return 0.0;
    return st->kind_total[k];
}

double cm_kind_tou_total(const cm_state_t *st, cm_kind_t kind,
                         cm_tou_class_t bucket) {
    if (!st) return 0.0;
    int k = (int)kind;
    int b = (int)bucket;
    if (k < 0 || k >= CM_KIND_COUNT || b < 0 || b > 2) return 0.0;
    return st->kind_tou_total[k][b];
}

double cm_carbon_total(const cm_state_t *st) {
    return st ? st->carbon_kg_total : 0.0;
}

uint64_t cm_dropped_reports(const cm_state_t *st) {
    return st ? st->dropped_reports : 0;
}

uint64_t cm_rejected_jump_total(const cm_state_t *st) {
    return st ? st->rejected_jump : 0;
}

uint64_t cm_rejected_clock_total(const cm_state_t *st) {
    return st ? st->rejected_clock : 0;
}

uint64_t cm_rejected_bad_total(const cm_state_t *st) {
    return st ? st->rejected_bad : 0;
}

uint64_t cm_latest_seq(const cm_state_t *st) {
    return st ? st->seq : 0;
}

int cm_report_json(const cm_report_t *report, char *buf, size_t cap) {
    if (!report || !buf || cap == 0) return -1;
    const char *fmt =
        "{\"schema\":\"carbon-metering-pack/v1\",\"seq\":%llu,"
        "\"ts_ms\":%llu,\"elec_peak_kwh\":%.4f,\"elec_flat_kwh\":%.4f,"
        "\"elec_valley_kwh\":%.4f,\"elec_total_kwh\":%.4f,"
        "\"water_m3\":%.4f,\"gas_m3\":%.4f,\"heat_gj\":%.4f,"
        "\"carbon_kg_total\":%.4f,\"dropped_reports\":%llu,"
        "\"rejected_jump\":%llu,\"rejected_clock\":%llu,"
        "\"rejected_bad\":%llu,\"factor_source\":\"placeholder-config\"}";
    int need = snprintf(NULL, 0, fmt, (unsigned long long)report->seq,
                        (unsigned long long)report->ts_ms,
                        report->elec_peak_kwh, report->elec_flat_kwh,
                        report->elec_valley_kwh, report->elec_total_kwh,
                        report->water_m3, report->gas_m3, report->heat_gj,
                        report->carbon_kg_total,
                        (unsigned long long)report->dropped_reports,
                        (unsigned long long)report->rejected_jump,
                        (unsigned long long)report->rejected_clock,
                        (unsigned long long)report->rejected_bad);
    if (need < 0 || (size_t)need >= cap) return -1;
    int wrote = snprintf(buf, cap, fmt, (unsigned long long)report->seq,
                         (unsigned long long)report->ts_ms,
                         report->elec_peak_kwh, report->elec_flat_kwh,
                         report->elec_valley_kwh, report->elec_total_kwh,
                         report->water_m3, report->gas_m3, report->heat_gj,
                         report->carbon_kg_total,
                         (unsigned long long)report->dropped_reports,
                         (unsigned long long)report->rejected_jump,
                         (unsigned long long)report->rejected_clock,
                         (unsigned long long)report->rejected_bad);
    if (wrote != need) return -1;
    return wrote;
}
