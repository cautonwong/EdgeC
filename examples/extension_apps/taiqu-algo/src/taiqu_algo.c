/**
 * @file taiqu_algo.c
 * @brief 台区算法包实现：定点整数、无堆分配、无全局可写状态。
 * 规格与口径见 include/taiqu_algo.h 与 docs/evidence/TAIQU-001/spec.md。
 */
#include "taiqu_algo.h"

#include <string.h>

/* num/den rounded half away from zero; den must be > 0. */
static int64_t div_round(int64_t num, int64_t den) {
    if (num >= 0) {
        return (num + den / 2) / den;
    }
    return -((-num + den / 2) / den);
}

/* part*1000/whole in permille; 0 when whole <= 0. */
static int32_t permille_of(int64_t part, int64_t whole) {
    if (whole <= 0) {
        return 0;
    }
    return (int32_t)div_round(part * 1000, whole);
}

static uint64_t isqrt_u64(uint64_t x) {
    uint64_t root = 0;
    uint64_t bit = 1ULL << 62;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (x >= root + bit) {
            x -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

void taiqu_config_default(taiqu_config_t *cfg) {
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->dt_min = 15;
    cfg->start_hour = 0;
    cfg->min_avg_ma = 5000;
    cfg->unbalance_warn_permille = 150; /* 15%, same cut as dcu_power_quality */
    cfg->unbalance_alarm_permille = 250;
    cfg->exceed_share_warn_permille = 100;
    cfg->exceed_share_alarm_permille = 100;
    cfg->fixed_loss_wh = 0;
    cfg->tech_loss_permille = 30; /* 3% technical loss starting point */
    cfg->loss_residual_warn_permille = 20;
    cfg->loss_residual_alarm_permille = 50;
    cfg->min_coverage_permille = 900;
    cfg->zero_total_max_wh = 1000;
    cfg->drop_permille = 500;
    cfg->drop_min_first_wh = 20000;
    cfg->spike_ratio_permille = 8000;
    cfg->spike_min_wh = 5000;
    cfg->night_start_hour = 0;
    cfg->night_end_hour = 5;
    cfg->night_share_permille = 600;
    cfg->night_min_total_wh = 10000;
    cfg->stuck_min_intervals = 48;
    cfg->reverse_min_count = 3;
    cfg->weight_zero = 40;
    cfg->weight_drop = 50;
    cfg->weight_spike = 30;
    cfg->weight_night = 20;
    cfg->weight_stuck = 40;
    cfg->weight_reverse = 50;
    cfg->score_warn = 40;
    cfg->score_alarm = 80;
}

int32_t taiqu_unbalance_permille(int32_t ia_ma, int32_t ib_ma, int32_t ic_ma) {
    int64_t sum = (int64_t)ia_ma + ib_ma + ic_ma;
    if (sum <= 0) {
        return 0;
    }
    /* epsilon = max|I - sum/3| / (sum/3) = max|3I - sum| / sum. */
    int64_t dev_a = 3LL * ia_ma - sum;
    int64_t dev_b = 3LL * ib_ma - sum;
    int64_t dev_c = 3LL * ic_ma - sum;
    if (dev_a < 0) dev_a = -dev_a;
    if (dev_b < 0) dev_b = -dev_b;
    if (dev_c < 0) dev_c = -dev_c;
    int64_t dev = dev_a;
    if (dev_b > dev) dev = dev_b;
    if (dev_c > dev) dev = dev_c;
    return (int32_t)div_round(dev * 1000, sum);
}

int32_t taiqu_neutral_ma(int32_t ia_ma, int32_t ib_ma, int32_t ic_ma) {
    int64_t a = ia_ma;
    int64_t b = ib_ma;
    int64_t c = ic_ma;
    int64_t sq = a * a + b * b + c * c - a * b - b * c - c * a;
    if (sq <= 0) {
        return 0;
    }
    return (int32_t)isqrt_u64((uint64_t)sq);
}

static taiqu_status_t validate(const taiqu_config_t *cfg, const taiqu_interval_t *intervals,
                               uint32_t interval_count, const taiqu_meter_t *meters,
                               uint32_t meter_count, const taiqu_report_t *report) {
    if (!cfg || !intervals || !report || (meter_count > 0 && !meters)) {
        return TAIQU_ERR_NULL;
    }
    if (interval_count == 0 || interval_count > TAIQU_MAX_INTERVALS ||
        meter_count > TAIQU_MAX_METERS) {
        return TAIQU_ERR_RANGE;
    }
    if (cfg->dt_min < 1 || cfg->dt_min > 1440 || cfg->start_hour < 0 || cfg->start_hour > 23 ||
        cfg->unbalance_warn_permille > cfg->unbalance_alarm_permille ||
        cfg->loss_residual_warn_permille > cfg->loss_residual_alarm_permille ||
        cfg->score_warn > cfg->score_alarm || cfg->night_start_hour < 0 ||
        cfg->night_start_hour > 23 || cfg->night_end_hour < 0 ||
        cfg->night_end_hour > 24 ||
        cfg->night_start_hour == cfg->night_end_hour) {
        return TAIQU_ERR_CONFIG;
    }
    for (uint32_t t = 0; t < interval_count; t++) {
        const taiqu_interval_t *in = &intervals[t];
        if (in->ia_ma < 0 || in->ia_ma > TAIQU_MAX_CURRENT_MA || in->ib_ma < 0 ||
            in->ib_ma > TAIQU_MAX_CURRENT_MA || in->ic_ma < 0 ||
            in->ic_ma > TAIQU_MAX_CURRENT_MA || in->supply_wh < 0 ||
            in->supply_wh > TAIQU_MAX_INTERVAL_WH || in->user_sum_wh < 0 ||
            in->user_sum_wh > TAIQU_MAX_INTERVAL_WH) {
            return TAIQU_ERR_RANGE;
        }
    }
    for (uint32_t m = 0; m < meter_count; m++) {
        if (!meters[m].wh || meters[m].phase > 3) {
            return TAIQU_ERR_RANGE;
        }
        for (uint32_t t = 0; t < interval_count; t++) {
            int32_t wh = meters[m].wh[t];
            if (wh < -TAIQU_MAX_METER_WH || wh > TAIQU_MAX_METER_WH) {
                return TAIQU_ERR_RANGE;
            }
        }
    }
    return TAIQU_OK;
}

static taiqu_verdict_t verdict3(bool alarm, bool warn) {
    if (alarm) {
        return TAIQU_VERDICT_ALARM;
    }
    return warn ? TAIQU_VERDICT_WARN : TAIQU_VERDICT_OK;
}

static void analyze_intervals(const taiqu_config_t *cfg, const taiqu_interval_t *intervals,
                              uint32_t count, taiqu_report_t *r) {
    int64_t weighted_eps = 0; /* sum(epsilon * Iavg) */
    int64_t weight_sum = 0;   /* sum(Iavg) */
    int64_t phase_sum[3] = {0, 0, 0};
    uint32_t heavy_count[3] = {0, 0, 0};
    uint32_t light_count[3] = {0, 0, 0};
    uint32_t over_warn = 0;
    uint32_t over_alarm = 0;
    int64_t neutral_sum = 0;

    for (uint32_t t = 0; t < count; t++) {
        const taiqu_interval_t *in = &intervals[t];
        if (!in->valid) {
            continue;
        }
        r->intervals_valid++;
        r->supply_total_wh += in->supply_wh;
        r->user_total_wh += in->user_sum_wh;
        int64_t loss = in->supply_wh - in->user_sum_wh;
        if (loss < 0) {
            r->negative_loss_intervals++;
        }
        r->tech_loss_total_wh +=
            cfg->fixed_loss_wh + div_round(in->supply_wh * cfg->tech_loss_permille, 1000);

        int32_t cur[3] = {in->ia_ma, in->ib_ma, in->ic_ma};
        int64_t iavg = ((int64_t)cur[0] + cur[1] + cur[2]) / 3;
        if (iavg < cfg->min_avg_ma) {
            r->unbalance_masked_low_load++;
            continue;
        }
        r->unbalance_samples++;
        int32_t eps = taiqu_unbalance_permille(cur[0], cur[1], cur[2]);
        weighted_eps += (int64_t)eps * iavg;
        weight_sum += iavg;
        if (eps > r->unbalance_max_permille) {
            r->unbalance_max_permille = eps;
        }
        if (eps > cfg->unbalance_warn_permille) {
            over_warn++;
        }
        if (eps > cfg->unbalance_alarm_permille) {
            over_alarm++;
        }
        int heavy = 0;
        int light = 0;
        for (int p = 1; p < 3; p++) {
            if (cur[p] > cur[heavy]) heavy = p;
            if (cur[p] < cur[light]) light = p;
        }
        heavy_count[heavy]++;
        light_count[light]++;
        for (int p = 0; p < 3; p++) {
            phase_sum[p] += cur[p];
        }
        int32_t neutral = taiqu_neutral_ma(cur[0], cur[1], cur[2]);
        neutral_sum += neutral;
        if (neutral > r->neutral_max_ma) {
            r->neutral_max_ma = neutral;
        }
    }

    r->coverage_permille = permille_of(r->intervals_valid, count);
    r->data_insufficient = r->coverage_permille < cfg->min_coverage_permille;
    r->loss_total_wh = r->supply_total_wh - r->user_total_wh;
    r->residual_total_wh = r->loss_total_wh - r->tech_loss_total_wh;
    r->loss_rate_permille = permille_of(r->loss_total_wh, r->supply_total_wh);
    r->residual_rate_permille = permille_of(r->residual_total_wh, r->supply_total_wh);
    r->loss_verdict = verdict3(r->residual_rate_permille >= cfg->loss_residual_alarm_permille,
                               r->residual_rate_permille >= cfg->loss_residual_warn_permille);

    if (r->unbalance_samples == 0) {
        r->heavy_phase = -1;
        r->light_phase = -1;
        r->unbalance_verdict = TAIQU_VERDICT_OK;
        return;
    }
    r->unbalance_weighted_permille = (int32_t)div_round(weighted_eps, weight_sum);
    r->unbalance_over_warn_share_permille = permille_of(over_warn, r->unbalance_samples);
    r->unbalance_over_alarm_share_permille = permille_of(over_alarm, r->unbalance_samples);
    r->neutral_mean_ma = (int32_t)div_round(neutral_sum, r->unbalance_samples);
    r->heavy_phase = 0;
    r->light_phase = 0;
    for (int p = 1; p < 3; p++) {
        if (heavy_count[p] > heavy_count[r->heavy_phase]) r->heavy_phase = p;
        if (light_count[p] > light_count[r->light_phase]) r->light_phase = p;
    }
    for (int p = 0; p < 3; p++) {
        r->phase_mean_ma[p] = (int32_t)div_round(phase_sum[p], r->unbalance_samples);
    }
    int32_t diff = r->phase_mean_ma[r->heavy_phase] - r->phase_mean_ma[r->light_phase];
    r->suggested_transfer_ma = diff > 0 ? diff / 2 : 0;
    r->unbalance_verdict = verdict3(
        r->unbalance_weighted_permille >= cfg->unbalance_alarm_permille ||
            r->unbalance_over_alarm_share_permille >= cfg->exceed_share_alarm_permille,
        r->unbalance_weighted_permille >= cfg->unbalance_warn_permille ||
            r->unbalance_over_warn_share_permille >= cfg->exceed_share_warn_permille);
}

static bool is_night(const taiqu_config_t *cfg, uint32_t t) {
    int64_t minute = (int64_t)cfg->start_hour * 60 + (int64_t)t * cfg->dt_min;
    int32_t hour = (int32_t)((minute / 60) % 24);
    if (cfg->night_start_hour < cfg->night_end_hour) {
        return hour >= cfg->night_start_hour && hour < cfg->night_end_hour;
    }
    /* Cross-midnight window, e.g. 22:00-05:00. */
    return hour >= cfg->night_start_hour || hour < cfg->night_end_hour;
}

static void score_meter(const taiqu_config_t *cfg, const taiqu_interval_t *intervals,
                        uint32_t count, const taiqu_meter_t *meter, taiqu_anomaly_t *out,
                        int64_t phase_energy[4]) {
    memset(out, 0, sizeof(*out));
    out->meter_id = meter->meter_id;
    int64_t first = 0;
    int64_t second = 0;
    int64_t night = 0;
    int64_t positive = 0;
    int32_t peak = 0;
    uint32_t valid = 0;
    bool all_equal = true;
    int32_t first_value = 0;
    bool have_value = false;

    for (uint32_t t = 0; t < count; t++) {
        if (!intervals[t].valid) {
            continue;
        }
        valid++;
        int32_t wh = meter->wh[t];
        out->total_wh += wh;
        if (t < count / 2) {
            first += wh;
        } else {
            second += wh;
        }
        if (wh > 0) {
            positive += wh;
            if (is_night(cfg, t)) {
                night += wh;
            }
        }
        if (wh > peak) {
            peak = wh;
        }
        if (wh == 0) {
            out->zero_intervals++;
        }
        if (wh < 0) {
            out->reverse_intervals++;
        }
        if (!have_value) {
            first_value = wh;
            have_value = true;
        } else if (wh != first_value) {
            all_equal = false;
        }
    }
    phase_energy[meter->phase] += positive;

    if (first > 0) {
        out->drop_permille = (int32_t)(1000 - div_round(second * 1000, first));
    }
    if (positive > 0 && valid > 0) {
        /* peak / (positive/valid) in permille, without floating point. */
        out->spike_ratio_permille = (int32_t)div_round((int64_t)peak * valid * 1000, positive);
        out->night_share_permille = permille_of(night, positive);
    }

    if (meter->active && out->total_wh <= cfg->zero_total_max_wh) {
        out->flags |= TAIQU_FLAG_ZERO;
        out->score += cfg->weight_zero;
    }
    if (first >= cfg->drop_min_first_wh && out->drop_permille >= cfg->drop_permille) {
        out->flags |= TAIQU_FLAG_DROP;
        out->score += cfg->weight_drop;
    }
    if (peak >= cfg->spike_min_wh && out->spike_ratio_permille >= cfg->spike_ratio_permille) {
        out->flags |= TAIQU_FLAG_SPIKE;
        out->score += cfg->weight_spike;
    }
    if (positive >= cfg->night_min_total_wh &&
        out->night_share_permille >= cfg->night_share_permille) {
        out->flags |= TAIQU_FLAG_NIGHT;
        out->score += cfg->weight_night;
    }
    if (all_equal && have_value && first_value != 0 && valid >= cfg->stuck_min_intervals) {
        out->flags |= TAIQU_FLAG_STUCK;
        out->score += cfg->weight_stuck;
    }
    if (out->reverse_intervals >= cfg->reverse_min_count) {
        out->flags |= TAIQU_FLAG_REVERSE;
        out->score += cfg->weight_reverse;
    }
}

/* Insert into sorted Top-K (score desc, meter_id asc); no allocation. */
static void topk_insert(taiqu_anomaly_t *out, uint32_t cap, uint32_t *filled,
                        const taiqu_anomaly_t *item) {
    if (cap == 0) {
        return;
    }
    uint32_t pos = *filled < cap ? *filled : cap - 1;
    if (*filled == cap) {
        const taiqu_anomaly_t *last = &out[cap - 1];
        if (item->score < last->score ||
            (item->score == last->score && item->meter_id > last->meter_id)) {
            return;
        }
    }
    while (pos > 0) {
        const taiqu_anomaly_t *prev = &out[pos - 1];
        if (prev->score > item->score ||
            (prev->score == item->score && prev->meter_id < item->meter_id)) {
            break;
        }
        if (pos < cap) {
            out[pos] = out[pos - 1];
        }
        pos--;
    }
    out[pos] = *item;
    if (*filled < cap) {
        (*filled)++;
    }
}

taiqu_status_t taiqu_analyze(const taiqu_config_t *cfg, const taiqu_interval_t *intervals,
                             uint32_t interval_count, const taiqu_meter_t *meters,
                             uint32_t meter_count, taiqu_anomaly_t *anomalies_out,
                             uint32_t anomaly_cap, taiqu_report_t *report) {
    taiqu_status_t status = validate(cfg, intervals, interval_count, meters, meter_count, report);
    if (status != TAIQU_OK) {
        return status;
    }
    if (anomaly_cap > 0 && !anomalies_out) {
        return TAIQU_ERR_NULL;
    }
    memset(report, 0, sizeof(*report));
    report->intervals_total = interval_count;
    report->meters_total = meter_count;
    report->heavy_phase = -1;
    report->light_phase = -1;

    analyze_intervals(cfg, intervals, interval_count, report);

    int64_t phase_energy[4] = {0, 0, 0, 0};
    uint32_t filled = 0;
    for (uint32_t m = 0; m < meter_count; m++) {
        taiqu_anomaly_t item;
        score_meter(cfg, intervals, interval_count, &meters[m], &item, phase_energy);
        if (item.score <= 0) {
            continue;
        }
        report->meters_flagged++;
        if (item.score > report->anomaly_max_score) {
            report->anomaly_max_score = item.score;
        }
        topk_insert(anomalies_out, anomaly_cap, &filled, &item);
    }
    int64_t energy_total = phase_energy[0] + phase_energy[1] + phase_energy[2] + phase_energy[3];
    for (int p = 0; p < 4; p++) {
        report->phase_energy_share_permille[p] = permille_of(phase_energy[p], energy_total);
    }
    report->anomaly_verdict =
        verdict3(report->anomaly_max_score >= cfg->score_alarm,
                 report->anomaly_max_score >= cfg->score_warn);
    report->overall_verdict = report->unbalance_verdict;
    if (report->loss_verdict > report->overall_verdict) {
        report->overall_verdict = report->loss_verdict;
    }
    if (report->anomaly_verdict > report->overall_verdict) {
        report->overall_verdict = report->anomaly_verdict;
    }
    return TAIQU_OK;
}
