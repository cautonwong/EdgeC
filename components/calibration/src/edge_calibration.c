#include "edge_calibration.h"

#include <math.h>
#include <string.h>

struct edge_calib_s {
    edge_calib_cfg_t cfg;
    bool has_last;
    double last_published;
    bool has_now;
    uint64_t last_now;
    edge_calib_alarm_t alarm;
    bool pending_active;
    edge_calib_alarm_t pending_target;
    uint64_t pending_since;
};

static bool cfg_all_finite(const edge_calib_cfg_t *cfg) {
    return isfinite(cfg->a) && isfinite(cfg->b) && isfinite(cfg->c) && isfinite(cfg->d) &&
           isfinite(cfg->deadband_abs) && isfinite(cfg->deadband_ratio) &&
           isfinite(cfg->high_alarm_val) && isfinite(cfg->low_alarm_val) &&
           isfinite(cfg->hysteresis_band) && isfinite(cfg->min_clamp) && isfinite(cfg->max_clamp);
}

int edge_calib_validate_cfg(const edge_calib_cfg_t *cfg) {
    if (!cfg) return -1;
    if (!cfg_all_finite(cfg)) return -1;
    if (cfg->deadband_abs < 0.0) return -1;
    if (cfg->deadband_ratio < 0.0 || cfg->deadband_ratio > 1.0) return -1;
    if (cfg->hysteresis_band < 0.0) return -1;
    if (!(cfg->min_clamp < cfg->max_clamp)) return -1;
    if (cfg->enable_high) {
        if (cfg->high_alarm_val < cfg->min_clamp || cfg->high_alarm_val > cfg->max_clamp) return -1;
        if (cfg->high_alarm_val - cfg->hysteresis_band < cfg->min_clamp) return -1;
    }
    if (cfg->enable_low) {
        if (cfg->low_alarm_val < cfg->min_clamp || cfg->low_alarm_val > cfg->max_clamp) return -1;
        if (cfg->low_alarm_val + cfg->hysteresis_band > cfg->max_clamp) return -1;
    }
    if (cfg->enable_high && cfg->enable_low) {
        if (!(cfg->low_alarm_val < cfg->high_alarm_val)) return -1;
        if (!(cfg->hysteresis_band < cfg->high_alarm_val - cfg->low_alarm_val)) return -1;
    }
    return 0;
}

size_t edge_calib_storage_size(void) {
    return sizeof(edge_calib_t);
}

size_t edge_calib_storage_alignment(void) {
    return _Alignof(edge_calib_t);
}

edge_calib_t *edge_calib_init_in(void *storage, size_t storage_size, const edge_calib_cfg_t *cfg) {
    if (!storage || storage_size < sizeof(edge_calib_t)) return NULL;
    if ((uintptr_t)storage % _Alignof(edge_calib_t) != 0) return NULL;
    if (edge_calib_validate_cfg(cfg) != 0) return NULL;
    edge_calib_t *st = (edge_calib_t *)storage;
    memset(st, 0, sizeof(*st));
    st->cfg = *cfg;
    st->alarm = EDGE_CALIB_ALARM_NONE;
    st->pending_target = EDGE_CALIB_ALARM_NONE;
    return st;
}

int edge_calib_calibrate(const edge_calib_cfg_t *cfg, double raw_x, double *out_y,
                         bool *out_clamped) {
    if (edge_calib_validate_cfg(cfg) != 0 || !out_y || !out_clamped) return -1;
    if (!isfinite(raw_x)) return -1;
    double y = ((cfg->a * raw_x + cfg->b) * raw_x + cfg->c) * raw_x + cfg->d;
    bool clamped = false;
    if (y > cfg->max_clamp) {
        y = cfg->max_clamp;
        clamped = true;
    } else if (y < cfg->min_clamp) {
        y = cfg->min_clamp;
        clamped = true;
    } else if (isnan(y)) {
        return -1;
    }
    *out_y = y;
    *out_clamped = clamped;
    return 0;
}

static edge_calib_alarm_t next_alarm(const edge_calib_cfg_t *cfg, edge_calib_alarm_t current,
                                     double y) {
    switch (current) {
    case EDGE_CALIB_ALARM_NONE:
        if (cfg->enable_high && y >= cfg->high_alarm_val) return EDGE_CALIB_ALARM_HIGH;
        if (cfg->enable_low && y <= cfg->low_alarm_val) return EDGE_CALIB_ALARM_LOW;
        return EDGE_CALIB_ALARM_NONE;
    case EDGE_CALIB_ALARM_HIGH:
        if (cfg->enable_low && y <= cfg->low_alarm_val) return EDGE_CALIB_ALARM_LOW;
        if (y <= cfg->high_alarm_val - cfg->hysteresis_band && y < cfg->high_alarm_val)
            return EDGE_CALIB_ALARM_NONE;
        return EDGE_CALIB_ALARM_HIGH;
    case EDGE_CALIB_ALARM_LOW:
        if (cfg->enable_high && y >= cfg->high_alarm_val) return EDGE_CALIB_ALARM_HIGH;
        if (y >= cfg->low_alarm_val + cfg->hysteresis_band && y > cfg->low_alarm_val)
            return EDGE_CALIB_ALARM_NONE;
        return EDGE_CALIB_ALARM_LOW;
    }
    return current;
}

static edge_calib_event_t transition_event(edge_calib_alarm_t from, edge_calib_alarm_t to) {
    if (to == EDGE_CALIB_ALARM_HIGH) return EDGE_CALIB_EVENT_HIGH_RAISED;
    if (to == EDGE_CALIB_ALARM_LOW) return EDGE_CALIB_EVENT_LOW_RAISED;
    if (to == EDGE_CALIB_ALARM_NONE) {
        if (from == EDGE_CALIB_ALARM_HIGH) return EDGE_CALIB_EVENT_HIGH_CLEARED;
        if (from == EDGE_CALIB_ALARM_LOW) return EDGE_CALIB_EVENT_LOW_CLEARED;
    }
    return EDGE_CALIB_EVENT_NONE;
}

int edge_calib_push(edge_calib_t *st, double raw_x, uint64_t now_ms, edge_calib_result_t *out) {
    if (!st || !out) return -1;
    if (!isfinite(raw_x)) return -1;
    if (st->has_now && now_ms < st->last_now) return -1;
    double y = 0.0;
    bool clamped = false;
    if (edge_calib_calibrate(&st->cfg, raw_x, &y, &clamped) != 0) return -1;

    bool published;
    if (!st->has_last) {
        published = true;
    } else if (st->cfg.deadband_abs == 0.0 && st->cfg.deadband_ratio == 0.0) {
        published = true;
    } else {
        double abs_threshold = st->cfg.deadband_abs;
        double rel_threshold = st->cfg.deadband_ratio * fabs(st->last_published);
        double threshold = rel_threshold > abs_threshold ? rel_threshold : abs_threshold;
        published = fabs(y - st->last_published) > threshold;
    }
    if (published) {
        st->has_last = true;
        st->last_published = y;
    }
    st->has_now = true;
    st->last_now = now_ms;

    edge_calib_alarm_t current = st->alarm;
    edge_calib_alarm_t target = next_alarm(&st->cfg, current, y);
    edge_calib_event_t event = EDGE_CALIB_EVENT_NONE;
    if (target == current) {
        st->pending_active = false;
    } else if (st->cfg.debounce_ms == 0u) {
        event = transition_event(current, target);
        current = target;
        st->pending_active = false;
    } else if (st->pending_active && st->pending_target == target) {
        if (now_ms - st->pending_since >= (uint64_t)st->cfg.debounce_ms) {
            event = transition_event(current, target);
            current = target;
            st->pending_active = false;
        }
    } else {
        st->pending_active = true;
        st->pending_target = target;
        st->pending_since = now_ms;
    }
    st->alarm = current;

    out->value = y;
    out->published = published;
    out->clamped = clamped;
    out->alarm = current;
    out->event = event;
    return 0;
}

void edge_calib_reset(edge_calib_t *st) {
    if (!st) return;
    st->has_last = false;
    st->last_published = 0.0;
    st->has_now = false;
    st->last_now = 0u;
    st->alarm = EDGE_CALIB_ALARM_NONE;
    st->pending_active = false;
    st->pending_target = EDGE_CALIB_ALARM_NONE;
    st->pending_since = 0u;
}
