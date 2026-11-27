/**
 * @file iems_bess_cycle.c
 * @brief P5-03c: pure one-tick BESS expansion cycle.
 *
 * See the header for the composition order and the v3 reference.
 */

#include "iems_bess_cycle.h"

iems_bess_cycle_status_t iems_bess_cycle_step(const iems_bess_cycle_state_t *st,
                                              const iems_bess_cycle_in_t *in,
                                              iems_bess_cycle_out_t *out) {
    (void)st;
    (void)in;
    (void)out;
    return IEMS_BESS_CYCLE_BAD_CONFIG;
}
