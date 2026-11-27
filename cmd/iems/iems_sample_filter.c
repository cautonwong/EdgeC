/**
 * @file iems_sample_filter.c
 * @brief P5-03c: caller-owned ring of samples and last-N extrema.
 *
 * See the header for the rules and the v3 references.
 */

#include "iems_sample_filter.h"

void iems_sample_filter_append(iems_sample_filter_t *f, double value) {
    if (f == NULL || f->values == NULL || f->cap == 0) return;

    f->values[f->pos] = value;
    f->pos = (f->pos + 1) % f->cap;
    if (f->pos == 0) f->full = true;
}

static iems_filter_status_t window_bounds(const iems_sample_filter_t *f, size_t last_n,
                                          size_t *start, size_t *count) {
    if (f == NULL || f->values == NULL || f->cap == 0 || last_n == 0 || last_n > f->cap) {
        return IEMS_FILTER_BAD_CONFIG;
    }

    size_t n = last_n;
    if (!f->full && n > f->pos) n = f->pos;
    if (n == 0) return IEMS_FILTER_BAD_CONFIG;

    *start = f->pos >= n ? f->pos - n : f->cap - (n - f->pos);
    *count = n;
    return IEMS_FILTER_OK;
}

static iems_filter_status_t extremum(const iems_sample_filter_t *f, size_t last_n, bool want_max,
                                     double *out) {
    if (out == NULL) return IEMS_FILTER_BAD_CONFIG;

    size_t start = 0;
    size_t count = 0;
    const iems_filter_status_t status = window_bounds(f, last_n, &start, &count);
    if (status != IEMS_FILTER_OK) return status;

    const double *values = f->values;
    double best = values[start];
    if (f->pos >= count) {
        for (size_t i = start + 1; i < f->pos; i++) {
            if (want_max ? best < values[i] : best > values[i]) best = values[i];
        }
    } else {
        for (size_t i = start + 1; i < f->cap; i++) {
            if (want_max ? best < values[i] : best > values[i]) best = values[i];
        }
        for (size_t i = 0; i < f->pos; i++) {
            if (want_max ? best < values[i] : best > values[i]) best = values[i];
        }
    }

    *out = best;
    return IEMS_FILTER_OK;
}

iems_filter_status_t iems_sample_filter_max(const iems_sample_filter_t *f, size_t last_n,
                                            double *out) {
    return extremum(f, last_n, true, out);
}

iems_filter_status_t iems_sample_filter_min(const iems_sample_filter_t *f, size_t last_n,
                                            double *out) {
    return extremum(f, last_n, false, out);
}
