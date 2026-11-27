/**
 * @file iems_strategy_group.c
 * @brief P5-03d c3: fixed-order arbitration over injected strategy instances.
 */

#include "iems_strategy_group.h"

#include <stddef.h>
#include <string.h>

iems_strategy_result_t iems_strategy_group_step(const iems_strategy_group_t *g,
                                                const iems_strategy_input_t *in,
                                                iems_strategy_output_t *final) {
    if (g == NULL || in == NULL || final == NULL) return IEMS_STRAT_BAD_CONFIG;
    memset(final, 0, sizeof *final);
    return IEMS_STRAT_BAD_CONFIG;
}
