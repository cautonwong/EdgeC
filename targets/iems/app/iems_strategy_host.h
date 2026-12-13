/**
 * @file iems_strategy_host.h
 * @brief P5-03b c9: app strategy host, the composition root of the five-slot
 * strategy group.
 *
 * Ownership. The aggregate root owns the coordinator and calls
 * iems_coordinator_init before create; the host borrows it and never
 * initializes, resets or frees it. The host owns the SOC/PF/EV adapter
 * contexts and the five-slot group in caller-provided opaque storage. cfg,
 * the period table and ev_phase are copied at create, so clearing the
 * caller's objects afterwards cannot change a later tick.
 *
 * One host per process. The three adapter constructors and the coordinator's
 * economic/anti-rev constructors return process-static descriptors and
 * rebind their self pointer on every call. A second live host would silently
 * retarget the first host's slots, so create_in rejects a second host while
 * one is alive; destroy releases the guard. The coordinator entry also
 * rebinds the economic/anti-rev descriptor to its coord on every tick, so
 * the process must also run one coordinator.
 *
 * Tick contract. step validates the snapshot, writes the per-tick PF/EV
 * context fields, builds the coordinator port from
 * IEMS_COORDINATOR_CYCLE_PORT_INIT (never a zeroed port: zero online flags
 * mean offline), and calls
 * iems_coordinator_evaluate_cycle_periods_port exactly once. The port is
 * private to the host; the caller never sees the group or the adapter
 * contexts. now_ms is the caller's monotonic millisecond clock: it must be
 * > 0 and strictly greater than the last accepted tick. minute_of_day is the
 * caller's local wall clock, 0..1439; UINT16_MAX means invalid and makes the
 * coordinator see an invalid hour.
 *
 * The group always has the five slots in the fixed order
 * SOC -> economic -> anti-rev -> PF -> EV. They are never NULL and never
 * change for the host's lifetime. The EV slot stays even when the cfg
 * disables EV, so the adapter's own IDLE path resets the phase.
 *
 * group_result is the coordinator's last group result and the only result
 * signal the host exposes. When it is not IEMS_STRAT_OK, pcs_p_kw is the
 * coordinator's retained target, not a fresh decision of this tick. The group
 * records only the P channel, so a PF slot failure is invisible here; it
 * currently surfaces only as the PF slot not committing Q (recorded residual).
 *
 * Pure: no heap, IO or threads; the only mutable global is the singleton
 * owner pointer, managed symmetrically by create/destroy. No wall clock is
 * read.
 */

#ifndef IEMS_STRATEGY_HOST_H
#define IEMS_STRATEGY_HOST_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_ev_phase.h"
#include "iems_microgrid_coordinator.h"
#include "iems_pf_alloc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Caller-owned storage; the internal layout stays private. A static assert in
 * iems_strategy_host.c pins sizeof(struct iems_strategy_host_s) below this. */
#define IEMS_STRATEGY_HOST_STORAGE_BYTES 4096

typedef struct {
    alignas(max_align_t) uint8_t raw[IEMS_STRATEGY_HOST_STORAGE_BYTES];
} iems_strategy_host_storage_t;

typedef struct iems_strategy_host_s iems_strategy_host_t;

typedef struct {
    iems_microgrid_coordinator_t *coord; /* borrowed; already initialized */
    iems_strategy_config_t cfg;          /* copied at create */
    const iems_td_period_t *periods;     /* copied at create, <= 24 entries */
    size_t period_count;
    iems_ev_phase_cfg_t ev_phase; /* copied when EV is enabled */
    bool pf_enabled;              /* v3 EnPFCtrl; not in the strategy cfg */
    double ev_grid_threshold_kw;  /* default when u.ev.max_load_kw <= 0 */
    double ev_cp_max_kw;          /* pcu_power_limit */
    uint32_t beat_ms;             /* 0 -> 100; 1..99 rejected */
} iems_strategy_host_config_t;

typedef struct {
    uint64_t now_ms;        /* monotonic, > 0, strictly increasing per host */
    uint16_t minute_of_day; /* 0..1439; UINT16_MAX = invalid */
    double p_grid_kw, p_pv_kw, p_load_kw, p_ev_kw, soc_pct;
    double grid_q_kvar, grid_pf, grid_s_kva;
    bool grid_online, all_online, any_pcs_online;
    double q_avail_kvar;
    /* Borrowed for this call only; required when pf_unit_count > 0. */
    const iems_pf_alloc_unit_t *pf_units;
    iems_pf_alloc_out_t *pf_out_units;
    size_t pf_unit_count;
    bool ev_bess_active, ev_grid_power_stable;
    double ev_max_grid_kw;
} iems_strategy_host_tick_t;

typedef struct {
    double pcs_p_kw, pcs_q_kvar, pv_limit_kw, ev_limit_kw;
    bool has_ev_limit;
    bool has_pcs_q; /* this beat's group set the Q bit; pcs_q_kvar is a decision only then */
    iems_strategy_result_t group_result;
    bool anti_reverse_active, demand_shaving_active;
    double demand_15min_avg_kw;
    uint64_t ts_ms;
} iems_strategy_host_output_t;

/* Returns NULL on an invalid config or a second live host, with out_error set
 * to a static code ("config", "coord", "period_count", "periods", "beat_ms",
 * "ev_phase", "ev_cp_max", "ev_threshold", "soc_keep", "pf_target",
 * "pf_deadband", "pf_p_min", "owner"). Every rejection except "owner" zeroes
 * the storage first, so a failed create leaves no half-initialized host; the
 * owner rejection leaves the live host untouched. On success out_error is
 * NULL. */
iems_strategy_host_t *iems_strategy_host_create_in(iems_strategy_host_storage_t *storage,
                                                   const iems_strategy_host_config_t *cfg,
                                                   const char **out_error);

/* NULL-safe; releases the singleton guard and zeroes the storage. The borrowed
 * coordinator is left untouched. */
void iems_strategy_host_destroy(iems_strategy_host_t *host);

/* One strategy beat. Returns 0 and writes every out field, or -1 with out
 * untouched and zero coordinator calls (NULL arguments, now_ms == 0,
 * now_ms <= the last accepted tick, pf_unit_count > IEMS_PF_ALLOC_MAX_UNITS,
 * pf_unit_count > 0 with a NULL array, or a coordinator failure). An accepted
 * beat calls the coordinator port entry exactly once. */
int iems_strategy_host_step(iems_strategy_host_t *host, const iems_strategy_host_tick_t *tick,
                            iems_strategy_host_output_t *out);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_HOST_H */
