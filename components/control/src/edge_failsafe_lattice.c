#include "edge_failsafe_lattice.h"

#include <string.h>

typedef struct {
    edge_fs_level_t level;
    uint64_t hold_until_ms; /**< downgrade/clear blocked while now < this */
    bool active;
} fs_vote_t;

struct edge_failsafe_s {
    uint32_t feasible_mask;
    fs_vote_t votes[EDGE_FS_MAX_SOURCES];
};

/* Preset infeasibility fallback: each level maps to the next safer action
 * that does not need the missing capability. EMERGENCY_TRIP is terminal. */
static const edge_fs_level_t k_fallback[EDGE_FS_LEVEL_COUNT] = {
    EDGE_FS_NORMAL,        /* NORMAL: terminal */
    EDGE_FS_NORMAL,        /* WARN -> NORMAL (alarm path unavailable) */
    EDGE_FS_RAMP_ZERO,     /* HOLD_POWER -> RAMP_ZERO */
    EDGE_FS_EMERGENCY_TRIP,/* RAMP_ZERO -> EMERGENCY_TRIP */
    EDGE_FS_RAMP_ZERO,     /* ISLAND_PROTECT -> RAMP_ZERO (no black-start) */
    EDGE_FS_EMERGENCY_TRIP /* EMERGENCY_TRIP: terminal, always feasible */
};

size_t edge_failsafe_storage_size(void) {
    return sizeof(edge_failsafe_t);
}

edge_failsafe_t *edge_failsafe_init_in(void *storage, size_t storage_size,
                                       const edge_failsafe_config_t *cfg) {
    if (!storage || storage_size < sizeof(edge_failsafe_t)) {
        return NULL;
    }
    edge_failsafe_t *fs = (edge_failsafe_t *)storage;
    memset(fs, 0, sizeof(*fs));
    fs->feasible_mask = cfg ? cfg->feasible_mask : 0u;
    return fs;
}

static bool level_feasible(const edge_failsafe_t *fs, edge_fs_level_t level) {
    if (level == EDGE_FS_EMERGENCY_TRIP || fs->feasible_mask == 0u) {
        return true;
    }
    return (fs->feasible_mask & (1u << (uint32_t)level)) != 0u;
}

int edge_failsafe_vote(edge_failsafe_t *fs, uint32_t source, edge_fs_level_t level,
                       uint32_t hold_ms, uint64_t now_ms) {
    if (!fs || source >= EDGE_FS_MAX_SOURCES || level < EDGE_FS_NORMAL ||
        level >= EDGE_FS_LEVEL_COUNT) {
        return -1;
    }
    fs_vote_t *vote = &fs->votes[source];
    if (vote->active && level < vote->level && now_ms < vote->hold_until_ms) {
        return 1; /* debounced: standing higher vote keeps its hold window */
    }
    if (level == EDGE_FS_NORMAL) {
        vote->active = false;
        vote->level = EDGE_FS_NORMAL;
        vote->hold_until_ms = 0;
        return 0;
    }
    uint64_t hold_until_ms =
        (uint64_t)hold_ms > UINT64_MAX - now_ms ? UINT64_MAX : now_ms + (uint64_t)hold_ms;
    /* A same-level re-vote may extend the dwell, never shorten a window
     * that is still running. */
    if (vote->active && level == vote->level && vote->hold_until_ms > hold_until_ms) {
        hold_until_ms = vote->hold_until_ms;
    }
    vote->active = true;
    vote->level = level;
    vote->hold_until_ms = hold_until_ms;
    return 0;
}

int edge_failsafe_clear(edge_failsafe_t *fs, uint32_t source, uint64_t now_ms) {
    return edge_failsafe_vote(fs, source, EDGE_FS_NORMAL, 0u, now_ms);
}

edge_failsafe_result_t edge_failsafe_evaluate(const edge_failsafe_t *fs, uint64_t now_ms) {
    (void)now_ms; /* votes persist until cleared; hold gates downgrades only */
    edge_failsafe_result_t result = {
        .requested = EDGE_FS_NORMAL,
        .effective = EDGE_FS_NORMAL,
        .winner_mask = 0u,
        .fell_back = false,
    };
    if (!fs) {
        result.requested = EDGE_FS_EMERGENCY_TRIP;
        result.effective = EDGE_FS_EMERGENCY_TRIP;
        return result;
    }
    for (uint32_t i = 0; i < EDGE_FS_MAX_SOURCES; i++) {
        const fs_vote_t *vote = &fs->votes[i];
        if (!vote->active) {
            continue;
        }
        if (vote->level > result.requested) {
            result.requested = vote->level;
            result.winner_mask = 1u << i;
        } else if (vote->level == result.requested) {
            result.winner_mask |= 1u << i;
        }
    }
    edge_fs_level_t level = result.requested;
    while (!level_feasible(fs, level)) {
        level = k_fallback[level];
    }
    result.effective = level;
    result.fell_back = level != result.requested;
    return result;
}

int edge_failsafe_vote_fire(edge_failsafe_t *fs, int fire_stage, bool pcs_emergency_stop,
                            uint32_t hold_ms, uint64_t now_ms) {
    edge_fs_level_t level = EDGE_FS_NORMAL;
    if (pcs_emergency_stop || fire_stage >= 2) {
        level = EDGE_FS_EMERGENCY_TRIP;
    } else if (fire_stage == 1) {
        level = EDGE_FS_WARN;
    }
    return edge_failsafe_vote(fs, EDGE_FS_SRC_FIRE, level, hold_ms, now_ms);
}

int edge_failsafe_vote_island(edge_failsafe_t *fs, bool islanded, uint32_t hold_ms,
                              uint64_t now_ms) {
    return edge_failsafe_vote(fs, EDGE_FS_SRC_ISLAND,
                              islanded ? EDGE_FS_ISLAND_PROTECT : EDGE_FS_NORMAL, hold_ms,
                              now_ms);
}

int edge_failsafe_vote_comms_lost(edge_failsafe_t *fs, bool lost, uint32_t hold_ms,
                                  uint64_t now_ms) {
    return edge_failsafe_vote(fs, EDGE_FS_SRC_COMMS,
                              lost ? EDGE_FS_RAMP_ZERO : EDGE_FS_NORMAL, hold_ms, now_ms);
}

int edge_failsafe_vote_app_crash(edge_failsafe_t *fs, bool quarantined, uint32_t hold_ms,
                                 uint64_t now_ms) {
    return edge_failsafe_vote(fs, EDGE_FS_SRC_APP,
                              quarantined ? EDGE_FS_HOLD_POWER : EDGE_FS_NORMAL, hold_ms,
                              now_ms);
}
