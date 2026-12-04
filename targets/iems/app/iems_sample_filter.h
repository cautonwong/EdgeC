/**
 * @file iems_sample_filter.h
 * @brief P5-03c: caller-owned ring of samples and last-N extrema.
 *
 * Migrates v3 src/ems/strategy/strategy_period_ctrl.c:541-661 (p1_filter): one
 * sample per second in a ring, with max/min over the last N seconds. The ring
 * storage and the cursor are caller-owned; this module owns only the append and
 * extremum rules. No IO, no clock, no globals, no allocation.
 *
 * Append: values[pos] = value; pos = (pos + 1) % cap; wrapping to pos == 0
 * sets full (v3:562-567). A NULL filter, NULL values or cap == 0 is a no-op.
 * Non-finite values are stored as given; the extrema do not test validity.
 *
 * Window: the most recent min(last_n, written) samples in write order, where
 * written is pos while !full and cap once full. When !full and last_n > pos,
 * last_n drops to pos (v3:578-581). A window of zero samples (fresh filter) is
 * BAD_CONFIG instead of v3's read of uninitialized data. The traversal follows
 * v3: start = pos >= n ? pos - n : cap - (n - pos); the first case scans
 * [start, pos), the second [start, cap) then [0, pos). Same input gives the
 * same output; ties keep the sample the comparison keeps.
 *
 * BAD_CONFIG: NULL filter, NULL values, NULL out, cap == 0, last_n == 0,
 * last_n > cap, or an empty window (not full and nothing appended yet). On
 * BAD_CONFIG *out is not written and the filter state is not modified.
 *
 * cap is the caller's entry count, intended 1..IEMS_FILTER_MAX_SAMPLES (1200 =
 * 20 min at 1 Hz, v3:545). Only cap == 0 is rejected because the storage
 * belongs to the caller. Pure: no IO, clock, globals or allocation, and no
 * stack array.
 */

#ifndef IEMS_SAMPLE_FILTER_H
#define IEMS_SAMPLE_FILTER_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_FILTER_MAX_SAMPLES 1200u

typedef struct {
    double *values; /* caller-owned, cap entries */
    size_t cap;     /* 1..IEMS_FILTER_MAX_SAMPLES */
    size_t pos;     /* next write position */
    bool full;      /* a write has wrapped, so all cap entries hold samples */
} iems_sample_filter_t;

typedef enum { IEMS_FILTER_OK = 0, IEMS_FILTER_BAD_CONFIG } iems_filter_status_t;

/* Writes one sample; the first write after a full ring evicts the oldest. */
void iems_sample_filter_append(iems_sample_filter_t *f, double value);

/* Extremum of the last last_n samples. BAD_CONFIG leaves *out untouched. */
iems_filter_status_t iems_sample_filter_max(const iems_sample_filter_t *f, size_t last_n,
                                            double *out);
iems_filter_status_t iems_sample_filter_min(const iems_sample_filter_t *f, size_t last_n,
                                            double *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_SAMPLE_FILTER_H */
