#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "config_load.h"
#include "dist_terminal.h"
#include "edge_paramset.h"
#include "edge_sbo.h"
#include "rt_coprocessor_sim.h"

#define SELFTEST_MEM 1024u

static uint32_t selftest_now(void *ctx) {
    return *(uint32_t *)ctx;
}

static int selftest_audit(void *ctx, const edge_paramset_audit_t *entry) {
    (void)ctx;
    (void)entry;
    return 0;
}

static int selftest(const char *role) {
    bool ftu = strcmp(role, "ftu") == 0;
    static char term_mem[SELFTEST_MEM];
    static char sbo_mem[SELFTEST_MEM];
    static char ps_mem[SELFTEST_MEM];
    if (dist_terminal_storage_size() > sizeof(term_mem) ||
        edge_sbo_storage_size() > sizeof(sbo_mem) ||
        edge_paramset_storage_size() > sizeof(ps_mem)) {
        return 1;
    }
    rt_coprocessor_sim_t sim;
    memset(&sim, 0, sizeof(sim));
    dist_terminal_config_t cfg = {
        .role = ftu ? DIST_ROLE_FTU : DIST_ROLE_DTU,
        .max_bays = ftu ? 0 : 16,
        .max_switches = ftu ? 1 : 2,
        .rt = rt_coprocessor_sim_port(&sim),
    };
    dist_terminal_t *term = dist_terminal_init_in(term_mem, sizeof(term_mem), &cfg);
    if (!term) return 2;

    rt_soe_record_t soe = {.seq = 1, .hw_ts_ns = 100, .point_id = 0,
                           .new_val = (uint8_t)DIST_SW_CLOSE};
    if (dist_terminal_apply_soe(term, &soe) != 0) return 3;
    dist_switch_state_t state = DIST_SW_BAD;
    if (dist_terminal_switch_state(term, 0, &state) != 0 || state != DIST_SW_CLOSE) return 4;

    uint32_t now = 1000;
    edge_sbo_config_t sbo_cfg = {.select_ttl_ms = 500, .now_ms = selftest_now, .now_ctx = &now};
    edge_sbo_t *sbo = edge_sbo_init_in(sbo_mem, sizeof(sbo_mem), &sbo_cfg);
    if (!sbo) return 5;
    if (edge_sbo_select(sbo, 0, 1, 7) != EDGE_SBO_OK) return 6;
    if (edge_sbo_operate(sbo, 0, 1, 7) != EDGE_SBO_OK) return 7;
    /* The RT coprocessor enforces its own SBO: select then operate. */
    if (dist_terminal_rt_command(term, 0, RT_SBO_SELECT, 1, 7) != 0) return 8;
    if (dist_terminal_rt_command(term, 0, RT_SBO_OPERATE, 1, 7) != 0) return 9;

    rt_coprocessor_sim_set_group_crc(&sim, 3, 0x12345678u);
    edge_paramset_audit_port_t audit = {.record = selftest_audit, .ctx = NULL};
    edge_paramset_t *ps = edge_paramset_init_in(ps_mem, sizeof(ps_mem), &audit);
    if (!ps) return 9;
    if (edge_paramset_activate(ps, 3, 0x12345678u, 0x12345678u, "selftest", now) != 0) return 10;
    if (edge_paramset_active_group(ps) != 3u) return 11;

    printf("[DIST-READY] role=%s\n", role);
    printf("[DIST-SELFTEST] soe=%d sbo_ops=%u group=%u crc_ok=%d\n", 1,
           rt_coprocessor_sim_sbo_ops(&sim), (unsigned)edge_paramset_active_group(ps),
           sim.group_crc[3] == 0x12345678u ? 1 : 0);
    return 0;
}

int main(int argc, char **argv) {
    /* Acceptance reads state lines from a pipe: stdout must be line buffered. */
    setvbuf(stdout, NULL, _IOLBF, 0);
    dist_target_config_t config;
    if (config_load(&config) != 0) return 2;
    bool selftest_mode = (argc > 1 && strcmp(argv[1], "--selftest") == 0) || config.selftest;
    if (selftest_mode) return selftest(config.role);
    printf("[DIST-READY] role=%s\n", config.role);
    return 0;
}
