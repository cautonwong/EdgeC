/**
 * @file iems_power_stable.c
 * @brief P5-03c: caller-owned 10-sample power stability window.
 *
 * See the header for the rules and the v3 reference.
 */

#include "iems_power_stable.h"

#include <math.h>

#define WINDOW_SIZE 10u /* matches values[10] in the header */

bool iems_power_stable_step(iems_power_stable_t *w, double value, double threshold_kw) {
    if (w == NULL || !isfinite(value) || !isfinite(threshold_kw) || threshold_kw <= 0.0) {
        return false;
    }

    if (w->count == WINDOW_SIZE) {
        w->sum -= w->values[w->index];
    } else {
        w->count++;
    }
    w->values[w->index] = value;
    w->sum += value;
    w->index = (w->index + 1) % WINDOW_SIZE;

    const double avg = w->sum / (double)w->count;
    double variance = 0.0;
    for (size_t i = 0; i < w->count; i++) {
        const double delta = w->values[i] - avg;
        variance += delta * delta;
    }
    variance /= (double)w->count;
    return variance < threshold_kw * threshold_kw;
}
