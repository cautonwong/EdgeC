/**
 * @file iems_power_stable.h
 * @brief P5-03c: caller-owned 10-sample power stability window.
 *
 * Migrates v3 src/ems/strategy/strategy_chargingpile.c:295-323
 * (check_power_is_stable): a sliding window of 10 samples decides whether the
 * power is stable. The caller owns the window and initializes it to {0}.
 *
 * Step, in the v3 order: when count == 10 subtract the evicted
 * values[index] from sum, else count++; write values[index] = value; sum +=
 * value; index = (index + 1) % 10; avg = sum / count;
 * variance = sum((values[i] - avg)^2 for i < count) / count; return
 * variance < threshold_kw * threshold_kw (strict, v3:322). While the window is
 * not full only values[0..count-1] hold written samples, in write order.
 *
 * threshold_kw is a power threshold in kW, so the compared variance is in
 * kW^2. An invalid step returns false and leaves the window unchanged: NULL
 * window, a non-finite value or threshold, or threshold_kw <= 0 (v3 would
 * compare against zero or a negative square; a caller error is not a stable
 * verdict). The first sample has variance 0 and is stable for any positive
 * finite threshold.
 *
 * Pure: no IO, clock, globals or allocation; the window is the only state.
 */

#ifndef IEMS_POWER_STABLE_H
#define IEMS_POWER_STABLE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double values[10];
    size_t count; /* 0..10 written samples */
    size_t index; /* next write position */
    double sum;   /* sum of the samples currently in the window */
} iems_power_stable_t;

/* Feeds one sample; true when the window variance is below threshold_kw^2. */
bool iems_power_stable_step(iems_power_stable_t *w, double value, double threshold_kw);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_POWER_STABLE_H */
