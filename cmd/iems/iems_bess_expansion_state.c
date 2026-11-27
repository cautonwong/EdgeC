/**
 * @file iems_bess_expansion_state.c
 * @brief P5-03c: pure BESS expansion activation state machine.
 *
 * Stub for the red commit. The green commit implements the v3 rules in the
 * header.
 */

#include "iems_bess_expansion_state.h"

#include <stddef.h>

iems_bess_expansion_status_t iems_bess_expansion_step(iems_bess_expansion_state_t *st,
                                                      const iems_bess_expansion_in_t *in,
                                                      iems_bess_expansion_out_t *out) {
    (void)st;
    (void)in;
    if (out != NULL) {
        out->active = false;
        out->mode = IEMS_BESS_MODE_IDLE;
    }
    return IEMS_BESS_EXPANSION_BAD_CONFIG;
}
