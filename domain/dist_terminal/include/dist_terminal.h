/**
 * @file dist_terminal.h
 * @brief Unified opaque FTU/DTU aggregate (parameterized by role).
 *
 * One aggregate supports role=FTU (one switch + reclose profile) and role=DTU
 * (N bays, multi-switch + aux IO). The Linux supervisory plane drives it; the
 * Hard-RT coprocessor connects only through rt_terminal_port_t.
 */
#ifndef EDGE_DIST_TERMINAL_H
#define EDGE_DIST_TERMINAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mms_server_port.h"
#include "rt_terminal_port.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DIST_TERMINAL_MAX_SWITCHES 16u
#define DIST_TERMINAL_MAX_BAYS 16u

typedef enum {
    DIST_ROLE_FTU = 0,
    DIST_ROLE_DTU = 1
} dist_terminal_role_t;

typedef enum {
    DIST_SW_OPEN = 0,
    DIST_SW_CLOSE = 1,
    DIST_SW_INTERMEDIATE = 2,
    DIST_SW_BAD = 3
} dist_switch_state_t;

typedef struct {
    dist_terminal_role_t role;
    uint16_t max_bays;
    uint16_t max_switches;
    rt_terminal_port_t rt;  /**< ops may be NULL: no RT coprocessor attached */
    mms_server_port_t mms;  /**< ops may be NULL: MMS disabled (open CI) */
} dist_terminal_config_t;

typedef struct dist_terminal_s dist_terminal_t;

/** @brief Caller-allocated storage size for one aggregate. */
size_t dist_terminal_storage_size(void);

/** @brief Init in caller storage; validates the role switch/bay limits. */
dist_terminal_t *dist_terminal_init_in(void *storage, size_t storage_size,
                                      const dist_terminal_config_t *cfg);

/**
 * @brief Apply one hardware-stamped SOE record.
 *
 * Strictly increasing `seq` only: a replayed or out-of-order record is
 * rejected with -1 (never silently reordered). The switch state and, when
 * bound, the MMS publisher observe the record.
 */
int dist_terminal_apply_soe(dist_terminal_t *t, const rt_soe_record_t *record);

/** @brief Read one switch state; -1 for an unknown id. */
int dist_terminal_switch_state(const dist_terminal_t *t, uint16_t switch_id,
                               dist_switch_state_t *out);

/** @brief One fault-capture chunk from the RT coprocessor (0 when idle). */
int dist_terminal_poll_fault(dist_terminal_t *t, rt_fault_chunk_t *out, uint8_t *buf,
                             size_t buf_cap);

/** @brief Relay an SBO command to the RT coprocessor. */
int dist_terminal_rt_command(dist_terminal_t *t, uint16_t switch_id, rt_sbo_op_t op,
                             uint8_t target_state, uint32_t token);

/** @brief Relay an atomic setting-group activation (CRC checked on the RT side). */
int dist_terminal_activate_setting_group(dist_terminal_t *t, uint16_t group_id, uint32_t crc32);

/** @brief RT health flags + last heartbeat; -1 when no RT port is bound. */
int dist_terminal_rt_health(const dist_terminal_t *t, uint32_t *state_flags,
                            uint64_t *last_heartbeat_ns);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_DIST_TERMINAL_H */
