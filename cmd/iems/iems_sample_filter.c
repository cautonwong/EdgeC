/**
 * @file iems_sample_filter.c
 * @brief P5-03c: caller-owned ring of samples and last-N extrema.
 *
 * See the header for the rules and the v3 references.
 */

#include "iems_sample_filter.h"

void iems_sample_filter_append(iems_sample_filter_t *f, double value) {
    (void)f;
    (void)value;
}

iems_filter_status_t iems_sample_filter_max(const iems_sample_filter_t *f, size_t last_n,
                                            double *out) {
    (void)f;
    (void)last_n;
    (void)out;
    return IEMS_FILTER_BAD_CONFIG;
}

iems_filter_status_t iems_sample_filter_min(const iems_sample_filter_t *f, size_t last_n,
                                            double *out) {
    (void)f;
    (void)last_n;
    (void)out;
    return IEMS_FILTER_BAD_CONFIG;
}
