/**
 * @file iems_strategy_host.c
 * @brief P5-03b c9: app strategy host placeholder (red phase).
 */

#include "iems_strategy_host.h"

struct iems_strategy_host_s {
    int unused;
};

iems_strategy_host_t *iems_strategy_host_create_in(iems_strategy_host_storage_t *storage,
                                                   const iems_strategy_host_config_t *cfg,
                                                   const char **out_error) {
    (void)storage;
    (void)cfg;
    if (out_error) *out_error = "stub";
    return NULL;
}

void iems_strategy_host_destroy(iems_strategy_host_t *host) {
    (void)host;
}

int iems_strategy_host_step(iems_strategy_host_t *host, const iems_strategy_host_tick_t *tick,
                            iems_strategy_host_output_t *out) {
    (void)host;
    (void)tick;
    (void)out;
    return -1;
}
