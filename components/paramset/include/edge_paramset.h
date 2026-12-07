/**
 * @file edge_paramset.h
 * @brief Versioned setting-group atomic switch with an immutable audit trail.
 *
 * Activation verifies the expected CRC32 before committing, keeps the old
 * group on mismatch, and reports one audit record per attempt through the
 * caller-owned port. The state machine never reads a clock; the caller passes
 * the monotonic timestamp of the attempt.
 */
#ifndef EDGE_PARAMSET_H
#define EDGE_PARAMSET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t old_group;
    uint16_t new_group;
    char operator_id[48];
    uint64_t mono_ts_ms;
    int result; /**< 0 committed, otherwise the rejection code */
} edge_paramset_audit_t;

typedef struct {
    int (*record)(void *ctx, const edge_paramset_audit_t *entry);
    void *ctx;
} edge_paramset_audit_port_t;

typedef struct edge_paramset_s edge_paramset_t;

size_t edge_paramset_storage_size(void);
edge_paramset_t *edge_paramset_init_in(void *storage, size_t storage_size,
                                       const edge_paramset_audit_port_t *audit);

/**
 * @brief Activate group_id if crc32 matches expected_crc32.
 *
 * -1 on argument/CRC mismatch or when no audit port is bound; the active group
 * is unchanged on any failure.
 */
int edge_paramset_activate(edge_paramset_t *ps, uint16_t group_id, uint32_t expected_crc32,
                           uint32_t crc32, const char *operator_id, uint64_t mono_ts_ms);

uint16_t edge_paramset_active_group(const edge_paramset_t *ps);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_PARAMSET_H */
