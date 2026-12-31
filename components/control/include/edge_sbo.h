/**
 * @file edge_sbo.h
 * @brief Select-Before-Operate state machine with monotonic expiry and audit.
 *
 * One instance guards N switches. OPERATE without an active, unexpired SELECT
 * for the same switch and token is rejected; a second SELECT on a switch that
 * already has one is rejected; CANCEL clears. Expiry uses the caller-supplied
 * monotonic millisecond clock (never gettimeofday). Every transition is
 * reported to the audit callback exactly once.
 */
#ifndef EDGE_SBO_H
#define EDGE_SBO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_SBO_MAX_SWITCHES 16u

typedef enum {
    EDGE_SBO_SELECT = 1,
    EDGE_SBO_OPERATE = 2,
    EDGE_SBO_CANCEL = 3
} edge_sbo_op_t;

typedef enum {
    EDGE_SBO_OK = 0,
    EDGE_SBO_ERR_NO_SELECT = -1,
    EDGE_SBO_ERR_EXPIRED = -2,
    EDGE_SBO_ERR_TOKEN = -3,
    EDGE_SBO_ERR_BUSY = -4,
    EDGE_SBO_ERR_ARG = -5
} edge_sbo_result_t;

typedef struct {
    uint32_t select_ttl_ms; /**< SELECT validity window in ms; 0 is rejected */
    uint64_t (*now_ms)(void *ctx); /**< caller-owned monotonic 64-bit millisecond clock */
    void *now_ctx;
    void (*audit)(void *ctx, uint16_t switch_id, edge_sbo_op_t op, uint32_t token,
                  int result); /**< one record per transition; may be NULL */
    void *audit_ctx;
} edge_sbo_config_t;

typedef struct edge_sbo_s edge_sbo_t;

size_t edge_sbo_storage_size(void);
edge_sbo_t *edge_sbo_init_in(void *storage, size_t storage_size, const edge_sbo_config_t *cfg);

int edge_sbo_select(edge_sbo_t *sbo, uint16_t switch_id, uint8_t target_state, uint32_t token);
int edge_sbo_operate(edge_sbo_t *sbo, uint16_t switch_id, uint8_t target_state, uint32_t token);
int edge_sbo_cancel(edge_sbo_t *sbo, uint16_t switch_id, uint32_t token);

/** @brief True when switch_id currently holds an unexpired SELECT. */
bool edge_sbo_selected(edge_sbo_t *sbo, uint16_t switch_id);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_SBO_H */
