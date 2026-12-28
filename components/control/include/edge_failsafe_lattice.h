/**
 * @file edge_failsafe_lattice.h
 * @brief Core failsafe escalation lattice: strict severity order arbitration.
 *
 * Fault sources (fire interlock, islanding/grid loss, comms loss, app crash,
 * manual) only vote; they never act directly. Each evaluation cycle the
 * lattice takes max(severity) as the single winner over the strict order
 * NORMAL < WARN < HOLD_POWER < RAMP_ZERO < ISLAND_PROTECT < EMERGENCY_TRIP.
 *
 * Debounce guards de-escalation only: escalation takes effect immediately,
 * while a vote's hold_ms is a minimum dwell during which same-source
 * downgrade votes and clear requests are ignored. A high-severity action
 * therefore clears only after every high source recovered and its hold
 * window expired. hold_ms == 0 means no debounce dwell: the vote stays
 * in effect until the same source downgrades or clears, and that
 * downgrade/clear then applies immediately, same millisecond included.
 *
 * If the winning level is physically infeasible on this hardware (declared
 * via feasible_mask, e.g. no black-start capability for ISLAND_PROTECT),
 * arbitration falls back along the preset table to a feasible level;
 * EMERGENCY_TRIP is always feasible and is the explicit hardware-safe
 * default. The result reports both requested and effective levels so a
 * fallback is never silent.
 *
 * Pure logic: fixed-size vote table, no allocation, no clock reads; the
 * caller supplies monotonic milliseconds. Storage is caller-allocated,
 * like edge_sbo.
 */
#ifndef EDGE_FAILSAFE_LATTICE_H
#define EDGE_FAILSAFE_LATTICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EDGE_FS_NORMAL = 0,
    EDGE_FS_WARN = 1,
    EDGE_FS_HOLD_POWER = 2,
    EDGE_FS_RAMP_ZERO = 3,
    EDGE_FS_ISLAND_PROTECT = 4,
    EDGE_FS_EMERGENCY_TRIP = 5,
    EDGE_FS_LEVEL_COUNT = 6
} edge_fs_level_t;

/* Vote source slots. Sources 5..15 are reserved for product fault domains. */
#define EDGE_FS_SRC_FIRE 0u     /**< fire safety interlock */
#define EDGE_FS_SRC_ISLAND 1u   /**< grid loss / islanding */
#define EDGE_FS_SRC_COMMS 2u    /**< cloud / BMS link loss */
#define EDGE_FS_SRC_APP 3u      /**< .eapp crash-loop quarantine */
#define EDGE_FS_SRC_MANUAL 4u   /**< operator / physical switch */
#define EDGE_FS_MAX_SOURCES 16u

typedef struct {
    /* Bit (1u << level) set means the level is physically feasible here.
     * 0 means every level is feasible. EMERGENCY_TRIP is forced feasible
     * regardless of the mask. */
    uint32_t feasible_mask;
} edge_failsafe_config_t;

typedef struct {
    edge_fs_level_t requested; /**< max severity over active votes */
    edge_fs_level_t effective; /**< requested after infeasibility fallback */
    uint32_t winner_mask;      /**< sources voting at the requested level */
    bool fell_back;            /**< effective != requested */
} edge_failsafe_result_t;

typedef struct edge_failsafe_s edge_failsafe_t;

size_t edge_failsafe_storage_size(void);
/** cfg may be NULL for defaults (all levels feasible). */
edge_failsafe_t *edge_failsafe_init_in(void *storage, size_t storage_size,
                                       const edge_failsafe_config_t *cfg);

/**
 * @brief Cast or refresh a source's vote.
 *
 * Escalation (level > current vote) applies immediately and restarts the
 * hold window; a same-level re-vote extends the window to
 * max(current hold_until, now_ms + hold_ms) and never shortens it.
 * A downgrade inside the current hold window is ignored
 * (debounce) and returns 1; the standing vote is unchanged. Voting
 * EDGE_FS_NORMAL is a clear request and follows the same debounce rule.
 *
 * @return 0 applied, 1 debounced (standing vote kept), -1 argument error.
 */
int edge_failsafe_vote(edge_failsafe_t *fs, uint32_t source, edge_fs_level_t level,
                       uint32_t hold_ms, uint64_t now_ms);

/** Clear a source's vote, subject to its hold window. Same returns as vote. */
int edge_failsafe_clear(edge_failsafe_t *fs, uint32_t source, uint64_t now_ms);

/** Arbitrate one cycle at now_ms. Votes stay until cleared or downgraded
 * after their hold window, so a latched fault never silently disappears;
 * sources are expected to re-vote their current state every cycle. */
edge_failsafe_result_t edge_failsafe_evaluate(const edge_failsafe_t *fs, uint64_t now_ms);

/* --- Unified voting adapters (minimal closed loop, ADR-0022) --- */

/**
 * @brief Map an iems fire interlock snapshot to a vote.
 *
 * fire_stage follows iems_fire_stage_t values (0 normal, 1 warning,
 * 2 alarm, 3 release) without depending on the domain header:
 * stage 1 -> WARN, stage >= 2 or pcs_emergency_stop -> EMERGENCY_TRIP,
 * otherwise a clear request.
 */
int edge_failsafe_vote_fire(edge_failsafe_t *fs, int fire_stage, bool pcs_emergency_stop,
                            uint32_t hold_ms, uint64_t now_ms);

/** Islanded (grid lost) votes ISLAND_PROTECT; feasibility fallback decides
 * what actually happens on hardware without black-start. */
int edge_failsafe_vote_island(edge_failsafe_t *fs, bool islanded, uint32_t hold_ms,
                              uint64_t now_ms);

/** Cloud/BMS link loss votes RAMP_ZERO (orderly power ramp-down). */
int edge_failsafe_vote_comms_lost(edge_failsafe_t *fs, bool lost, uint32_t hold_ms,
                                  uint64_t now_ms);

/** A quarantined crash-looping .eapp votes HOLD_POWER (freeze output at the
 * last safe setpoint instead of following a dead controller). */
int edge_failsafe_vote_app_crash(edge_failsafe_t *fs, bool quarantined, uint32_t hold_ms,
                                 uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_FAILSAFE_LATTICE_H */
