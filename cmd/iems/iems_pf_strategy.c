/**
 * @file iems_pf_strategy.c
 * @brief P5-03b c6: PF strategy-port adapter (red scaffold).
 */

#include "iems_pf_strategy.h"

static iems_strategy_result_t pf_step(void *self, const iems_strategy_input_t *in,
                                      iems_strategy_output_t *out) {
    (void)self;
    (void)in;
    (void)out;
    return IEMS_STRAT_BAD_CONFIG;
}

static const iems_strategy_ops_t PF_OPS = {.step = pf_step};

const iems_strategy_t *iems_pf_strategy(iems_pf_strategy_ctx_t *ctx) {
    static iems_strategy_t strategy = {
        .ops = &PF_OPS,
        .kind = IEMS_STRAT_PF,
        .role = IEMS_STRAT_ROLE_DECIDE,
        .period_ms = 1000,
    };
    strategy.self = ctx;
    return &strategy;
}
