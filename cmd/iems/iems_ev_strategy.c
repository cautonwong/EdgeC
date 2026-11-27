/**
 * @file iems_ev_strategy.c
 * @brief P5-03b c7: EV capacity strategy adapter for iems_strategy_group.
 */

#include "iems_ev_strategy.h"

#include <stddef.h>

static iems_strategy_result_t ev_step(void *self, const iems_strategy_input_t *in,
                                      iems_strategy_output_t *out) {
    (void)self;
    (void)in;
    (void)out;
    return IEMS_STRAT_BAD_CONFIG; /* red stub */
}

static const iems_strategy_ops_t EV_OPS = {.step = ev_step};

static iems_strategy_t g_ev = {
    .ops = &EV_OPS,
    .kind = IEMS_STRAT_EV_CAPACITY,
    .role = IEMS_STRAT_ROLE_DECIDE,
    .period_ms = 500u,
    .self = NULL,
};

const iems_strategy_t *iems_ev_strategy(iems_ev_strategy_ctx_t *ctx) {
    g_ev.self = ctx;
    return &g_ev;
}
