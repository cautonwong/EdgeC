/**
 * @file app_point_shm.h
 * @brief Host side of the per-app shared-memory point hot path (#627).
 *
 * One channel per app instance, created by the runtime and lent to the
 * product ports ctx. The layout contract lives in sdk/c/edge_app_point_shm.h
 * so the app SDK and the host share exactly one definition.
 *
 * The host is the only writer of the read segment; the app receives an
 * O_RDONLY fd (inode write bits stripped) and maps it PROT_READ, so neither
 * mmap(PROT_WRITE) nor pwrite can forge a slot. The publish ring is
 * app-writable and therefore untrusted: drain re-validates sequence, checksum
 * and generation here, and the caller re-authorizes handle/ownership/rate
 * before applying an entry.
 */
#ifndef APP_POINT_SHM_H
#define APP_POINT_SHM_H

#include <stddef.h>
#include <stdint.h>

#include "edge_app_host.h"
#include "edge_app_point_shm.h"

typedef struct app_point_shm app_point_shm_t;

/** Create both sealed segments plus the wake eventfd. NULL on failure;
 * the caller then simply runs the JSON/UDS path (fail-closed). */
app_point_shm_t *app_point_shm_create(void);
void app_point_shm_destroy(app_point_shm_t *shm);

/** Borrowed fds to inherit into the app process; -1 when absent. */
int app_point_shm_read_fd(const app_point_shm_t *shm);
int app_point_shm_publish_fd(const app_point_shm_t *shm);
int app_point_shm_wake_fd(const app_point_shm_t *shm);

/** Publish the current grant generation. Slots stamped with any other
 * generation stop serving local reads/publishes in the SDK. */
void app_point_shm_set_generation(app_point_shm_t *shm, uint64_t generation);
uint64_t app_point_shm_generation(const app_point_shm_t *shm);

/**
 * Record a resolved handle. access is app_host_access_t. Creates the slot
 * if needed; a full table is a no-op (that handle stays on JSON).
 */
void app_point_shm_note_resolved(app_point_shm_t *shm, uint32_t handle, uint32_t dense,
                                 uint8_t access, uint64_t generation);

/**
 * Refresh the projected value after the host authorized and read/published
 * it. publish_ready marks the handle eligible for ring publishes (set only
 * after a successful synchronous publish). No-op without a slot.
 */
void app_point_shm_refresh(app_point_shm_t *shm, uint32_t handle, uint32_t dense,
                           const app_host_sample_t *sample, uint64_t generation,
                           uint64_t refresh_mono_ms, int publish_ready);

/** Find the dense handle for a projected slot; 0 when present. */
int app_point_shm_slot_dense(const app_point_shm_t *shm, uint32_t handle, uint32_t *dense);

/** Visit every used slot (dirty-drain mirror). cb may refresh the slot.
 * Only the handle is exported: dense and access are derived by the host,
 * never trusted from the shared slot. Seqlock/checksum-valid slots only. */
typedef void (*app_point_shm_slot_cb_t)(void *ctx, uint32_t handle);
void app_point_shm_foreach_slot(app_point_shm_t *shm, app_point_shm_slot_cb_t cb, void *ctx);

/**
 * Drain queued publish entries. apply() returns 0 when the entry was
 * applied (authorized and written); any other return drops it. Entries
 * failing sequence/checksum/generation validation are dropped without
 * calling apply(). Returns the number applied. Bounded per call so a
 * flooding app cannot starve the host loop; leftover entries stay queued
 * and the caller re-wakes itself while app_point_shm_publish_pending()
 * is non-zero (the wake eventfd counter is consumed by the poll read).
 */
typedef int (*app_point_shm_apply_fn)(void *ctx, uint32_t handle,
                                      const app_host_sample_t *sample);
size_t app_point_shm_drain_publish(app_point_shm_t *shm, app_point_shm_apply_fn apply, void *ctx);

/** Queued publish entries not yet drained (clamped to the ring size). */
uint64_t app_point_shm_publish_pending(const app_point_shm_t *shm);

void app_point_shm_stats(const app_point_shm_t *shm, uint64_t *applied, uint64_t *dropped,
                         uint64_t *refreshes);

#endif /* APP_POINT_SHM_H */
