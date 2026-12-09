#include "dist_terminal.h"

#include <string.h>

struct dist_terminal_s {
    dist_terminal_config_t cfg;
    dist_switch_state_t switch_state[DIST_TERMINAL_MAX_SWITCHES];
    uint64_t last_soe_seq;
    bool has_soe;
    uint32_t faults_seen;
};

size_t dist_terminal_storage_size(void) {
    return sizeof(dist_terminal_t);
}

dist_terminal_t *dist_terminal_init_in(void *storage, size_t storage_size,
                                      const dist_terminal_config_t *cfg) {
    if (!storage || storage_size < sizeof(dist_terminal_t) || !cfg) return NULL;
    if (cfg->role != DIST_ROLE_FTU && cfg->role != DIST_ROLE_DTU) return NULL;
    if (cfg->role == DIST_ROLE_FTU && cfg->max_switches != 1u) return NULL;
    if (cfg->max_switches == 0u || cfg->max_switches > DIST_TERMINAL_MAX_SWITCHES) return NULL;
    if (cfg->max_bays > DIST_TERMINAL_MAX_BAYS) return NULL;
    if (cfg->role == DIST_ROLE_DTU && cfg->max_bays == 0u) return NULL;
    dist_terminal_t *t = (dist_terminal_t *)storage;
    memset(t, 0, sizeof(*t));
    t->cfg = *cfg;
    return t;
}

int dist_terminal_apply_soe(dist_terminal_t *t, const rt_soe_record_t *record) {
    if (!t || !record) return -1;
    if (t->has_soe && record->seq <= t->last_soe_seq) return -1;
    if (record->point_id >= t->cfg.max_switches) return -1;
    if (record->new_val > (uint8_t)DIST_SW_BAD) return -1;
    t->switch_state[record->point_id] = (dist_switch_state_t)record->new_val;
    t->last_soe_seq = record->seq;
    t->has_soe = true;
    if (t->cfg.mms.ops && t->cfg.mms.ops->publish_soe) {
        (void)t->cfg.mms.ops->publish_soe(t->cfg.mms.ctx, record);
    }
    return 0;
}

int dist_terminal_switch_state(const dist_terminal_t *t, uint16_t switch_id,
                               dist_switch_state_t *out) {
    if (!t || !out || switch_id >= t->cfg.max_switches) return -1;
    *out = t->switch_state[switch_id];
    return 0;
}

int dist_terminal_poll_fault(dist_terminal_t *t, rt_fault_chunk_t *out, uint8_t *buf,
                             size_t buf_cap) {
    if (!t || !out || !buf) return -1;
    if (!t->cfg.rt.ops || !t->cfg.rt.ops->poll_fault_chunk) return 0;
    int rc = t->cfg.rt.ops->poll_fault_chunk(t->cfg.rt.ctx, out, buf, buf_cap);
    if (rc > 0) t->faults_seen++;
    return rc;
}

int dist_terminal_rt_command(dist_terminal_t *t, uint16_t switch_id, rt_sbo_op_t op,
                             uint8_t target_state, uint32_t token) {
    if (!t || switch_id >= t->cfg.max_switches) return -1;
    if (!t->cfg.rt.ops || !t->cfg.rt.ops->sbo_command) return -1;
    return t->cfg.rt.ops->sbo_command(t->cfg.rt.ctx, switch_id, op, target_state, token);
}

int dist_terminal_activate_setting_group(dist_terminal_t *t, uint16_t group_id, uint32_t crc32) {
    if (!t || !t->cfg.rt.ops || !t->cfg.rt.ops->activate_setting_group) return -1;
    return t->cfg.rt.ops->activate_setting_group(t->cfg.rt.ctx, group_id, crc32);
}

int dist_terminal_rt_health(const dist_terminal_t *t, uint32_t *state_flags,
                            uint64_t *last_heartbeat_ns) {
    if (!t || !t->cfg.rt.ops || !t->cfg.rt.ops->get_health) return -1;
    return t->cfg.rt.ops->get_health(t->cfg.rt.ctx, state_flags, last_heartbeat_ns);
}
