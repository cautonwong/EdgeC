/**
 * @file iems_coordinator_strategies.c
 * @brief P5-03b c4: coordinator-side strategy adapters (red-commit stubs).
 */

#include "iems_coordinator_strategies.h"

iems_strategy_result_t iems_coordinator_group_step(const iems_strategy_group_t *g,
                                                   const iems_strategy_input_t *in,
                                                   iems_strategy_output_t *final) {
    (void)g;
    (void)in;
    (void)final;
    return IEMS_STRAT_BAD_CONFIG;
}

const iems_strategy_t *iems_coordinator_economic_strategy(iems_microgrid_coordinator_t *coord) {
    (void)coord;
    return NULL;
}

const iems_strategy_t *iems_coordinator_anti_rev_strategy(iems_microgrid_coordinator_t *coord) {
    (void)coord;
    return NULL;
}
