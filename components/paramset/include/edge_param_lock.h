/**
 * @file edge_param_lock.h
 * @brief Protection-setting metadata and the post-commissioning param lock.
 *
 * A setting table carries full metadata per parameter (unit, min, max,
 * increment, reboot_required, locked). Writes go through
 * edge_param_lock_set(), which enforces range, increment alignment and the
 * lock. After commissioning acceptance, param_lock_commit() locks the
 * whole table: every later write -- CLI, Web API or config import, as long
 * as it uses this entry point -- is rejected. Unlocking requires the
 * composition root's authorization port (physical button or dual-signature
 * token); with no port bound the lock cannot be opened.
 *
 * Pure logic: the descriptor table is caller-owned, storage is
 * caller-allocated, no clock reads, no IO.
 */
#ifndef EDGE_PARAM_LOCK_H
#define EDGE_PARAM_LOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;
    const char *unit;       /**< engineering unit, e.g. "A", "kW", "%" */
    double min;
    double max;
    double increment;       /**< step alignment from min; 0 = any value */
    bool reboot_required;   /**< change takes effect only after reboot */
    bool locked;            /**< write-protected (set by param_lock_commit) */
    double value;
} edge_param_desc_t;

/** Unlock authorization, implemented by the composition root. */
typedef struct {
    bool (*authorize_unlock)(void *ctx);
    void *ctx;
} edge_param_unlock_port_t;

typedef struct edge_param_lock_s edge_param_lock_t;

size_t edge_param_lock_storage_size(void);

/**
 * @brief Bind a lock to a caller-owned descriptor table.
 *
 * Validates every descriptor (name present, min <= max, increment >= 0,
 * value inside [min, max]); returns NULL on any invalid entry so a broken
 * table never becomes writable. unlock_port may be NULL (never unlockable).
 */
edge_param_lock_t *edge_param_lock_init_in(void *storage, size_t storage_size,
                                           edge_param_desc_t *descs, size_t count,
                                           const edge_param_unlock_port_t *unlock_port);

/**
 * @brief Write one parameter by name with range/increment/lock checks.
 *
 * @param reboot_pending optional out: true when the parameter needs a reboot
 *        to take effect (value is still recorded).
 * @return 0 written, -1 unknown name or argument error, -2 locked,
 *         -3 outside [min, max], -4 not aligned to increment.
 */
int edge_param_lock_set(edge_param_lock_t *lock, const char *name, double value,
                        bool *reboot_pending);

/** Read one parameter by name. @return 0 ok, -1 unknown name/argument. */
int edge_param_lock_get(const edge_param_lock_t *lock, const char *name, double *out);

/**
 * @brief Lock the whole table after commissioning acceptance.
 *
 * Sets locked on every descriptor and latches the committed state.
 * Idempotent. @return 0 committed, -1 argument error.
 */
int param_lock_commit(edge_param_lock_t *lock);

/** True after param_lock_commit() and before a successful unlock. */
bool edge_param_lock_committed(const edge_param_lock_t *lock);

/**
 * @brief Unlock via the authorization port.
 *
 * @return 0 unlocked, -1 argument error, -2 no port bound or not authorized
 *         (lock state unchanged).
 */
int edge_param_lock_unlock(edge_param_lock_t *lock);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_PARAM_LOCK_H */
