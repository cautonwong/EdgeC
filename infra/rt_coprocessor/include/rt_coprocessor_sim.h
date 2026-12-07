/**
 * @file rt_coprocessor_sim.h
 * @brief Deterministic host/CI oracle for the Hard-RT coprocessor port.
 *
 * The simulator owns no threads and no clocks: tests inject SOE records, fault
 * chunks, setting-group CRCs and health, then drive the same rt_terminal_port_t
 * the firmware adapter implements. It enforces SBO select/operate/cancel
 * semantics so product tests exercise a real state machine, not a stub.
 */
#ifndef EDGE_RT_COPROCESSOR_SIM_H
#define EDGE_RT_COPROCESSOR_SIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rt_terminal_port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RT_SIM_MAX_SOE 64u
#define RT_SIM_MAX_SWITCHES 16u
#define RT_SIM_MAX_CHUNKS 4u
#define RT_SIM_CHUNK_PAYLOAD 64u

typedef struct {
    uint32_t fault_id;
    uint32_t chunk_index;
    uint32_t total_chunks;
    uint32_t sample_rate_hz;
    uint64_t trigger_ts_ns;
    uint32_t payload_len;
    uint8_t payload[RT_SIM_CHUNK_PAYLOAD];
} rt_sim_chunk_t;

typedef struct {
    bool selected;
    uint8_t target_state;
    uint32_t token;
} rt_sim_switch_t;

typedef struct {
    rt_soe_record_t soe[RT_SIM_MAX_SOE];
    uint32_t soe_head;
    uint32_t soe_count;

    bool fault_armed;
    uint32_t fault_id;
    uint32_t fault_chunks;
    uint32_t fault_next;
    uint32_t fault_sample_rate;
    uint64_t fault_trigger_ts;
    uint8_t fault_payload[RT_SIM_CHUNK_PAYLOAD];
    uint32_t fault_payload_len;

    rt_sim_switch_t switches[RT_SIM_MAX_SWITCHES];

    uint16_t active_group;
    uint32_t group_crc[256];

    uint32_t health_flags;
    uint64_t last_heartbeat_ns;
    uint32_t sbo_ops;
} rt_coprocessor_sim_t;

/** @brief Bind the simulator behind the consumer port (caller-owned storage). */
rt_terminal_port_t rt_coprocessor_sim_port(rt_coprocessor_sim_t *sim);

/** @brief Inject one SOE record (appended to the pop queue). */
int rt_coprocessor_sim_push_soe(rt_coprocessor_sim_t *sim, const rt_soe_record_t *record);

/** @brief Arm one multi-chunk fault capture. */
void rt_coprocessor_sim_arm_fault(rt_coprocessor_sim_t *sim, uint32_t fault_id, uint32_t chunks,
                                  uint32_t sample_rate_hz, uint64_t trigger_ts_ns,
                                  const uint8_t *payload, uint32_t payload_len);

/** @brief Configure the expected CRC32 for one setting group. */
void rt_coprocessor_sim_set_group_crc(rt_coprocessor_sim_t *sim, uint16_t group_id, uint32_t crc);

void rt_coprocessor_sim_set_health(rt_coprocessor_sim_t *sim, uint32_t flags, uint64_t heartbeat_ns);

uint32_t rt_coprocessor_sim_sbo_ops(const rt_coprocessor_sim_t *sim);
uint16_t rt_coprocessor_sim_active_group(const rt_coprocessor_sim_t *sim);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_RT_COPROCESSOR_SIM_H */
