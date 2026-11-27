/**
 * @file iems_soc_strategy.c
 * @brief P5-03b c5: iems_strategy_t adapter over the pure SOC-keep evaluator.
 *
 * Red-first stub: the factory shape is final, step is not implemented yet.
 */

#include "iems_soc_strategy.h"

#include <stddef.h>
#include <string.h>

#define SOC_STRATEGY_PERIOD_MS 500u

static iems_strategy_result_t soc_step(void *self, const iems_strategy_input_t *in,
                                       iems_strategy_output_t *out) {
    (void)self;
    (void)in;
    if (out != NULL) {
        memset(out, 0, sizeof *out);
        out->result = IEMS_STRAT_IDLE;
        out->reason = "soc:idle";
    }
    return IEMS_STRAT_IDLE;
}

static const iems_strategy_ops_t SOC_KEEP_OPS = {.step = soc_step};

const iems_strategy_t *iems_soc_strategy(iems_soc_strategy_ctx_t *ctx) {
    static iems_strategy_t strategy = {
        .ops = &SOC_KEEP_OPS,
        .kind = IEMS_STRAT_SOC_KEEP,
        .role = IEMS_STRAT_ROLE_OVERRIDE,
        .period_ms = SOC_STRATEGY_PERIOD_MS,
    };
    strategy.self = ctx;
    return &strategy;
}
