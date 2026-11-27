/**
 * @file iems_pf_alloc.c
 * @brief P5-03c: pure per-PCS PF reactive allocation module.
 */

#include "iems_pf_alloc.h"

#include <math.h>

/* A unit participates while w_c >= 0.01 (v3 strategy_pf_ctrl.c:370). */
#define PF_ALLOC_MIN_WC 0.01

/* c and w_c for one unit; both 0 when a field is non-finite or overflows. */
static void unit_geometry(const iems_pf_alloc_unit_t *u, double *c_out, double *wc_out) {
    *c_out = 0.0;
    *wc_out = 0.0;
    if (!isfinite(u->weight) || !isfinite(u->p_max_kw) || !isfinite(u->p_cur_kw)) return;

    double p_cur = fabs(u->p_cur_kw);
    if (!(u->p_max_kw > p_cur)) return;

    double c = sqrt(u->p_max_kw * u->p_max_kw - p_cur * p_cur);
    double w = u->weight > 0.0 ? u->weight : 1.0;
    double wc = w * c;
    if (!isfinite(c) || !isfinite(wc)) return;

    *c_out = c;
    *wc_out = wc;
}

static bool unit_participates(const iems_pf_alloc_unit_t *u, double wc) {
    return u->eligible && wc >= PF_ALLOC_MIN_WC;
}

/* Clamp, 0.1 minimum step, then one decimal with C round (half away from 0). */
static double quantize_pct(double pct) {
    if (isnan(pct)) return 0.0;
    if (pct > 100.0) pct = 100.0;
    if (pct < -100.0) pct = -100.0;
    double mag = fabs(pct);
    if (mag > 0.0 && mag < 0.1) pct = pct > 0.0 ? 0.1 : -0.1;
    return round(pct * 10.0) / 10.0;
}

/* One unit's percentage; c <= 0.1 gives 0 (v3 :379-380). */
static double allocated_pct(double c, double wc, double q_total, double denominator) {
    if (c <= 0.1) return 0.0;
    return quantize_pct(q_total * wc / denominator / c * 100.0);
}

static void zero_outputs(iems_pf_alloc_out_t *out, size_t count) {
    size_t n = count < IEMS_PF_ALLOC_MAX_UNITS ? count : IEMS_PF_ALLOC_MAX_UNITS;
    for (size_t i = 0; i < n; i++) out[i] = (iems_pf_alloc_out_t){0};
}

static void set_status_only(iems_pf_alloc_result_t *result, iems_pf_alloc_status_t status) {
    *result = (iems_pf_alloc_result_t){0};
    result->status = status;
}

iems_pf_alloc_status_t iems_pf_alloc_plan(const iems_pf_alloc_unit_t *units, size_t count,
                                          double q_total, double q_avail,
                                          iems_pf_alloc_out_t *out,
                                          iems_pf_alloc_result_t *result) {
    if (!result) return IEMS_PF_ALLOC_BAD_CONFIG;

    if (!units || !out || count == 0 || count > IEMS_PF_ALLOC_MAX_UNITS) {
        set_status_only(result, IEMS_PF_ALLOC_BAD_CONFIG);
        if (out) zero_outputs(out, count);
        return IEMS_PF_ALLOC_BAD_CONFIG;
    }

    zero_outputs(out, count);
    if (!isfinite(q_total) || !isfinite(q_avail)) {
        set_status_only(result, IEMS_PF_ALLOC_BAD_CONFIG);
        return IEMS_PF_ALLOC_BAD_CONFIG;
    }

    double q = q_total;
    bool clipped = false;
    if (q_avail > 0.1) {
        double lo = -q_avail;
        double hi = q_avail;
        double qc = q_total < lo ? lo : (q_total > hi ? hi : q_total);
        clipped = qc != q_total;
        q = qc;
    }

    double weight_sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        double c, wc;
        unit_geometry(&units[i], &c, &wc);
        if (unit_participates(&units[i], wc)) weight_sum += wc;
    }
    if (weight_sum < PF_ALLOC_MIN_WC) {
        set_status_only(result, IEMS_PF_ALLOC_NO_CAPACITY);
        return IEMS_PF_ALLOC_NO_CAPACITY;
    }

    uint8_t dispatch_ok = 0;
    uint8_t dispatch_failed = 0;
    double weight_ok = 0.0;
    for (size_t i = 0; i < count; i++) {
        double c, wc;
        unit_geometry(&units[i], &c, &wc);
        if (!unit_participates(&units[i], wc)) continue;
        if (units[i].failed) {
            dispatch_failed++;
            continue;
        }
        dispatch_ok++;
        weight_ok += wc;
        out[i].pct = allocated_pct(c, wc, q, weight_sum);
    }

    if (dispatch_failed > 0 && dispatch_ok > 0 && weight_ok > PF_ALLOC_MIN_WC) {
        for (size_t i = 0; i < count; i++) {
            double c, wc;
            unit_geometry(&units[i], &c, &wc);
            if (!unit_participates(&units[i], wc) || units[i].failed) continue;
            out[i].pct = allocated_pct(c, wc, q, weight_ok);
        }
    }

    /* Capacity exists but every participating unit failed: a typed status, so
     * the caller cannot mistake this for a successful zero plan. */
    if (dispatch_ok == 0) {
        result->status = IEMS_PF_ALLOC_NO_DISPATCH;
        result->available_q = q;
        result->actual_q = 0.0;
        result->max_abs_pct = 0.0;
        result->dispatch_ok = 0;
        result->dispatch_failed = dispatch_failed;
        result->clipped = clipped;
        return IEMS_PF_ALLOC_NO_DISPATCH;
    }

    double actual_q = 0.0;
    double max_abs_pct = 0.0;
    for (size_t i = 0; i < count; i++) {
        double c, wc;
        unit_geometry(&units[i], &c, &wc);
        if (!unit_participates(&units[i], wc) || units[i].failed) continue;
        out[i].actual_q = out[i].pct / 100.0 * c;
        actual_q += out[i].actual_q;
        double mag = fabs(out[i].pct);
        if (mag > max_abs_pct) max_abs_pct = mag;
    }

    result->status = IEMS_PF_ALLOC_OK;
    result->available_q = q;
    result->actual_q = actual_q;
    result->max_abs_pct = max_abs_pct;
    result->dispatch_ok = dispatch_ok;
    result->dispatch_failed = dispatch_failed;
    result->clipped = clipped;
    return IEMS_PF_ALLOC_OK;
}
