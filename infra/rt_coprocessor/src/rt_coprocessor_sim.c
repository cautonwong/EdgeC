#include "rt_coprocessor_sim.h"

#include <string.h>

static int sim_poll_soe(void *ctx, rt_soe_record_t *out, size_t max_n, size_t *out_n) {
    rt_coprocessor_sim_t *sim = (rt_coprocessor_sim_t *)ctx;
    if (!sim || !out || !out_n) return -1;
    size_t n = 0;
    while (n < max_n && sim->soe_count > 0) {
        out[n++] = sim->soe[sim->soe_head];
        sim->soe_head = (sim->soe_head + 1u) % RT_SIM_MAX_SOE;
        sim->soe_count--;
    }
    *out_n = n;
    return 0;
}

static int sim_poll_fault_chunk(void *ctx, rt_fault_chunk_t *out, uint8_t *buf, size_t buf_cap) {
    rt_coprocessor_sim_t *sim = (rt_coprocessor_sim_t *)ctx;
    if (!sim || !out || !buf) return -1;
    if (!sim->fault_armed || sim->fault_next >= sim->fault_chunks) return 0;
    if (sim->fault_payload_len > buf_cap) return -1;
    memcpy(buf, sim->fault_payload, sim->fault_payload_len);
    *out = (rt_fault_chunk_t){
        .fault_id = sim->fault_id,
        .chunk_index = sim->fault_next,
        .total_chunks = sim->fault_chunks,
        .sample_rate_hz = sim->fault_sample_rate,
        .trigger_ts_ns = sim->fault_trigger_ts,
        .payload_len = sim->fault_payload_len,
        .payload = buf,
    };
    sim->fault_next++;
    if (sim->fault_next >= sim->fault_chunks) sim->fault_armed = false;
    return 1;
}

static int sim_sbo(void *ctx, uint16_t switch_id, rt_sbo_op_t op, uint8_t target_state,
                   uint32_t token) {
    rt_coprocessor_sim_t *sim = (rt_coprocessor_sim_t *)ctx;
    if (!sim || switch_id >= RT_SIM_MAX_SWITCHES) return -1;
    sim->sbo_ops++;
    rt_sim_switch_t *slot = &sim->switches[switch_id];
    switch (op) {
        case RT_SBO_SELECT:
            if (slot->selected) return -2;
            slot->selected = true;
            slot->target_state = target_state;
            slot->token = token;
            return 0;
        case RT_SBO_OPERATE:
            if (!slot->selected) return -3;
            if (slot->token != token) return -4;
            if (slot->target_state != target_state) return -5;
            slot->selected = false;
            return 0;
        case RT_SBO_CANCEL:
            if (!slot->selected) return -3;
            if (slot->token != token) return -4;
            slot->selected = false;
            return 0;
        default:
            return -1;
    }
}

static int sim_activate_group(void *ctx, uint16_t group_id, uint32_t crc32) {
    rt_coprocessor_sim_t *sim = (rt_coprocessor_sim_t *)ctx;
    if (!sim) return -1;
    if (sim->group_crc[group_id] != crc32) return -1;
    sim->active_group = group_id;
    return 0;
}

static int sim_get_health(void *ctx, uint32_t *state_flags, uint64_t *last_heartbeat_ns) {
    rt_coprocessor_sim_t *sim = (rt_coprocessor_sim_t *)ctx;
    if (!sim) return -1;
    if (state_flags) *state_flags = sim->health_flags;
    if (last_heartbeat_ns) *last_heartbeat_ns = sim->last_heartbeat_ns;
    return 0;
}

static const rt_terminal_port_ops_t k_sim_ops = {
    .poll_soe = sim_poll_soe,
    .poll_fault_chunk = sim_poll_fault_chunk,
    .sbo_command = sim_sbo,
    .activate_setting_group = sim_activate_group,
    .get_health = sim_get_health,
};

rt_terminal_port_t rt_coprocessor_sim_port(rt_coprocessor_sim_t *sim) {
    rt_terminal_port_t port = {.ops = &k_sim_ops, .ctx = sim};
    return port;
}

int rt_coprocessor_sim_push_soe(rt_coprocessor_sim_t *sim, const rt_soe_record_t *record) {
    if (!sim || !record) return -1;
    if (sim->soe_count >= RT_SIM_MAX_SOE) return -1;
    uint32_t tail = (sim->soe_head + sim->soe_count) % RT_SIM_MAX_SOE;
    sim->soe[tail] = *record;
    sim->soe_count++;
    return 0;
}

void rt_coprocessor_sim_arm_fault(rt_coprocessor_sim_t *sim, uint32_t fault_id, uint32_t chunks,
                                  uint32_t sample_rate_hz, uint64_t trigger_ts_ns,
                                  const uint8_t *payload, uint32_t payload_len) {
    if (!sim) return;
    sim->fault_armed = chunks > 0u;
    sim->fault_id = fault_id;
    sim->fault_chunks = chunks;
    sim->fault_next = 0u;
    sim->fault_sample_rate = sample_rate_hz;
    sim->fault_trigger_ts = trigger_ts_ns;
    sim->fault_payload_len = payload_len > RT_SIM_CHUNK_PAYLOAD ? RT_SIM_CHUNK_PAYLOAD : payload_len;
    if (payload && sim->fault_payload_len > 0) {
        memcpy(sim->fault_payload, payload, sim->fault_payload_len);
    }
}

void rt_coprocessor_sim_set_group_crc(rt_coprocessor_sim_t *sim, uint16_t group_id, uint32_t crc) {
    if (sim) sim->group_crc[group_id] = crc;
}

void rt_coprocessor_sim_set_health(rt_coprocessor_sim_t *sim, uint32_t flags,
                                   uint64_t heartbeat_ns) {
    if (!sim) return;
    sim->health_flags = flags;
    sim->last_heartbeat_ns = heartbeat_ns;
}

uint32_t rt_coprocessor_sim_sbo_ops(const rt_coprocessor_sim_t *sim) {
    return sim ? sim->sbo_ops : 0u;
}

uint16_t rt_coprocessor_sim_active_group(const rt_coprocessor_sim_t *sim) {
    return sim ? sim->active_group : 0u;
}
