/**
 * @file iems_capability_state.h
 * @brief G2 pilot: a capability's old/shadow/new state and coverage counter.
 *
 * old    = v3 is authoritative; EdgeC reads only and must not control.
 * shadow = EdgeC reads in parallel with v3; control commands stay dry-run.
 * new    = EdgeC is authoritative for the capability.
 *
 * Pure: parse and count only, no I/O and no mutable state. Startup wiring of
 * old/shadow/new lives in iems_capability_launch.[ch] and iems_app_assemble.
 */

#ifndef IEMS_CAPABILITY_STATE_H
#define IEMS_CAPABILITY_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_CAPABILITY_OLD = 0,
    IEMS_CAPABILITY_SHADOW = 1,
    IEMS_CAPABILITY_NEW = 2,
} iems_capability_state_t;

typedef struct {
    uint32_t total;
    uint32_t old_count;
    uint32_t shadow_count;
    uint32_t new_count;
    uint32_t invalid_count;
} iems_capability_coverage_t;

/* Exact lowercase "old"/"shadow"/"new"; anything else returns -1 and leaves
 * *out untouched. */
int iems_capability_state_parse(const char *raw, iems_capability_state_t *out);

/* "old"/"shadow"/"new"; "?" for an out-of-range value. */
const char *iems_capability_state_name(iems_capability_state_t state);

/* Control commands execute only when EdgeC is authoritative (new). */
bool iems_capability_control_allowed(iems_capability_state_t state);

/* Count per-item states. Returns 0; -1 with *out untouched when out is NULL,
 * when states is NULL with count != 0, or when count exceeds UINT32_MAX.
 * count == 0 with states == NULL is the valid empty report. */
int iems_capability_coverage(const iems_capability_state_t *states, size_t count,
                             iems_capability_coverage_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_CAPABILITY_STATE_H */
