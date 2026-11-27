/**
 * @file iems_power_stable.c
 * @brief P5-03c: caller-owned 10-sample power stability window.
 *
 * See the header for the rules and the v3 reference.
 */

#include "iems_power_stable.h"

bool iems_power_stable_step(iems_power_stable_t *w, double value, double threshold_kw) {
    (void)w;
    (void)value;
    (void)threshold_kw;
    return false;
}
