/**
 * @file iems_strategy_samples.c
 * @brief P5-03b c10a-s1: sample validation and strategy tick construction.
 *
 * See the header for the validation set and the load formula.
 */

#include "iems_strategy_samples.h"

iems_samples_status_t iems_samples_build(const iems_sample_cfg_t *cfg,
                                         const iems_sample_raw_t raw[4], uint64_t now_ms,
                                         uint16_t minute_of_day, bool grid_online, bool all_online,
                                         bool any_pcs_online, double p_ev_kw,
                                         iems_strategy_host_tick_t *out) {
    (void)cfg;
    (void)raw;
    (void)now_ms;
    (void)minute_of_day;
    (void)grid_online;
    (void)all_online;
    (void)any_pcs_online;
    (void)p_ev_kw;
    (void)out;
    return IEMS_SAMPLES_INVALID;
}

iems_samples_status_t iems_samples_read(const iems_sample_read_port_t *port,
                                        const iems_sample_cfg_t *cfg,
                                        iems_sample_raw_t out_raw[4]) {
    (void)port;
    (void)cfg;
    (void)out_raw;
    return IEMS_SAMPLES_INVALID;
}
