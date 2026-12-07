/**
 * @file rt_terminal_port.h
 * @brief Hard-RT protection coprocessor consumer port (FTU/DTU).
 *
 * The Linux supervisory plane owns IEC 104 / commercial IEC 61850 MMS,
 * setting-group lifecycle, COMTRADE packaging, SnF and UDS management. The
 * Hard-RT coprocessor owns kHz DMA sampling, hardware-stamped SOE, fault
 * pickup, local FA trip, reclosing and GOOSE. This header is the only
 * contract between the two planes: zero <uv.h>, zero zlog, fixed-width types.
 */
#ifndef EDGE_RT_TERMINAL_PORT_H
#define EDGE_RT_TERMINAL_PORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint64_t seq;
    uint64_t hw_ts_ns; /* hardware IRQ timestamp from the RT coprocessor */
    uint32_t point_id;
    uint8_t new_val; /* 0=OPEN, 1=CLOSE, 2=INTERMEDIATE, 3=BAD */
    uint8_t quality;
    uint16_t flags;
} rt_soe_record_t;

typedef struct {
    uint32_t fault_id;
    uint32_t chunk_index;
    uint32_t total_chunks;
    uint32_t sample_rate_hz;
    uint64_t trigger_ts_ns;
    uint32_t payload_len;
    const uint8_t *payload; /* caller-owned framing buffer */
} rt_fault_chunk_t;

typedef enum {
    RT_SBO_SELECT = 1,
    RT_SBO_OPERATE = 2,
    RT_SBO_CANCEL = 3
} rt_sbo_op_t;

typedef struct {
    int (*poll_soe)(void *ctx, rt_soe_record_t *out, size_t max_n, size_t *out_n);
    int (*poll_fault_chunk)(void *ctx, rt_fault_chunk_t *out, uint8_t *buf, size_t buf_cap);
    int (*sbo_command)(void *ctx, uint16_t switch_id, rt_sbo_op_t op, uint8_t target_state,
                       uint32_t token);
    int (*activate_setting_group)(void *ctx, uint16_t group_id, uint32_t crc32);
    int (*get_health)(void *ctx, uint32_t *rt_state_flags, uint64_t *last_heartbeat_ns);
} rt_terminal_port_ops_t;

typedef struct {
    const rt_terminal_port_ops_t *ops;
    void *ctx;
} rt_terminal_port_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_RT_TERMINAL_PORT_H */
