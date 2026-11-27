/* Red-phase stub for the P2-04a-s1 execution bridge: the behavior tests must
 * fail before the implementation exists. */
#include "iems_strategy_exec.h"

iems_strategy_exec_t *iems_strategy_exec_create_in(iems_strategy_exec_storage_t *storage,
                                                   const iems_strategy_exec_config_t *cfg,
                                                   const char **out_error) {
    (void)storage;
    (void)cfg;
    if (out_error) *out_error = "stub";
    return NULL;
}

void iems_strategy_exec_destroy(iems_strategy_exec_t *exec) {
    (void)exec;
}

int iems_strategy_exec_tick(iems_strategy_exec_t *exec, uint64_t now_ms,
                            iems_strategy_exec_result_t *out) {
    (void)exec;
    (void)now_ms;
    (void)out;
    return -1;
}
