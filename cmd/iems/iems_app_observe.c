/**
 * @file iems_app_observe.c
 * @brief P5-03b c10-observe: red stub. Replaced by the implementation.
 */

#include "iems_app_observe.h"

iems_sample_cfg_t iems_observe_sample_cfg_default(void) {
    return (iems_sample_cfg_t){0};
}

iems_observe_status_t iems_observe_init(iems_observe_ctx_t *ctx, iems_strategy_host_t *host,
                                        iems_sample_read_port_t port,
                                        const iems_sample_cfg_t *samples) {
    (void)ctx;
    (void)host;
    (void)port;
    (void)samples;
    return IEMS_OBSERVE_BAD_INPUT;
}

iems_observe_status_t iems_observe_tick(iems_observe_ctx_t *ctx, uint64_t now_ms,
                                        uint16_t minute_of_day, iems_observe_result_t *out) {
    (void)ctx;
    (void)now_ms;
    (void)minute_of_day;
    (void)out;
    return IEMS_OBSERVE_BAD_INPUT;
}

int iems_observe_read_shadow(void *user, uint32_t tag_id, iems_sample_raw_t *out) {
    (void)user;
    (void)tag_id;
    (void)out;
    return -1;
}
