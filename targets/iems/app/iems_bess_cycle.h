/**
 * @file iems_bess_cycle.h
 * @brief P5-03c: pure one-tick BESS expansion cycle.
 *
 * Composes the migrated activation state machine
 * (iems_bess_expansion_state.h) with the power steps
 * (iems_bess_expansion_power.h), as v3
 * src/ems/strategy/strategy_chargingpile.c:403-497 does. Order per tick:
 *   1. The activation step runs every tick and owns the enable reset, the
 *      mode filter, the 2 s entry and the 30 s exit arms.
 *   2. When it reports inactive, the expansion power is 0 and the ramp and
 *      overload states pass through byte-for-byte (v3:484 computes power only
 *      on the active path).
 *   3. When it reports active, the target ramp runs, the window target is
 *      target + 3 kW, the 10-slot overload window runs with a 1 kW filter and
 *      a 0 kW floor, and the power is max(pcs, 0) (v3:484-490).
 *
 * BAD_CONFIG is all or nothing: a NULL argument, any non-finite double input
 * or now_s < 0 zeroes out and copies the input state to out->next_state, so
 * a caller that committed next_state on OK only sees a rejected tick. A
 * sub-step BAD_CONFIG is propagated the same way.
 *
 * Clocks: now_ms is the activation timer clock in milliseconds. now_s is the
 * absolute epoch second the window timeout compares against, replacing v3's
 * several time(NULL) reads inside one call.
 *
 * Pure: no IO, tag access, clock read, globals or allocation. The caller owns
 * the state; the same state and input always give the same output and next
 * state.
 */

#ifndef IEMS_BESS_CYCLE_H
#define IEMS_BESS_CYCLE_H

#include <stdbool.h>
#include <stdint.h>

#include "iems_bess_expansion_power.h"
#include "iems_bess_expansion_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_bess_expansion_state_t activation;
    iems_bess_expansion_ramp_state_t ramp;
    iems_bess_expansion_overload_state_t overload;
} iems_bess_cycle_state_t;

typedef struct {
    bool en_powerexpansion;    /* v3 pcu_en_threshold */
    double target_kw;          /* v3 pcu_target_power: entry threshold and window target */
    double end_kw;             /* v3 pcu_end_threshold */
    double grid_kw;
    double pcs_power_kw;       /* PCS_power_all */
    bool pile_power_stable;
    double cfg_target_kw;      /* ramp cfg_target (pcu_target_power) */
    double max_load_limit_kw;  /* ramp max_load_limit */
    double discharge_max_kw;   /* overload pcs_max */
    uint64_t now_ms;
    int64_t now_s;             /* absolute epoch seconds */
} iems_bess_cycle_in_t;

typedef struct {
    bool active;
    iems_bess_mode_t mode;
    double power_kw;
    bool config_error; /* ramp ratio fallback */
    iems_bess_cycle_state_t next_state;
} iems_bess_cycle_out_t;

typedef enum {
    IEMS_BESS_CYCLE_OK = 0,
    IEMS_BESS_CYCLE_BAD_CONFIG
} iems_bess_cycle_status_t;

iems_bess_cycle_status_t iems_bess_cycle_step(const iems_bess_cycle_state_t *st,
                                              const iems_bess_cycle_in_t *in,
                                              iems_bess_cycle_out_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_BESS_CYCLE_H */
