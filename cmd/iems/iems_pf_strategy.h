/**
 * @file iems_pf_strategy.h
 * @brief P5-03b c6: PF strategy-port adapter over the pure PF core
 * (v3 strategy_pf_ctrl.c:582-930).
 *
 * Data shape: the consumer owns one iems_pf_strategy_ctx_t per PF strategy.
 * It carries the core state machine across ticks, the derived core config
 * cache, EnPFCtrl (ctx->enabled), the per-tick reactive availability and the
 * caller-owned per-PCS arrays. iems_pf_strategy() returns one static
 * iems_strategy_t (kind PF, role DECIDE, 1 s period, self = ctx); the static
 * instance cannot represent two PF contexts in one process.
 *
 * step maps the port config's u.pf block onto iems_pf_cfg_t
 * (en_pf_ctrl = ctx->enabled ? 1 : 0) and derives iems_pf_core_cfg_t from it:
 * safety pf target/deadband/hold with backoff 0.75, command ramp 0.03 and
 * feedback derate 0.30, gate hold = u.pf.hold_s and settle max 15 s. A
 * mapped cfg change rebuilds the core cfg but keeps the core state, matching
 * v3's reload (the PF state machine survives a config reload).
 *
 * Consumer contract, every tick before step: fill ctx->units (unit_count
 * entries), ctx->out_units (the same length, caller-owned) and
 * ctx->q_avail_kvar. The adapter runs the core on a stack shadow out array and
 * copies it into ctx->out_units only when the core dispatched, so a held,
 * failed or zero-commit tick leaves the consumer array untouched.
 * ctx->last_committed and ctx->last_out_count report that tick.
 *
 * Output: BAD_CONFIG on a bad port input, a non-finite mapped cfg field
 * (pf_target, deadband, p_min_kw) or a core config failure; IDLE when not
 * auto_mode or the core is DISABLED; otherwise OK with PCS_Q as the only bit,
 * pcs_q_kvar = the core's q_target and reason "pf:running", "pf:standby" or
 * "pf:fault" from the core status. It never writes the P, PV, PF or EV bits.
 * ts_ms is the port clock. now_s = clock.ts_ms / 1000 + 1 (a uniform offset,
 * so interval differences are preserved); ts_ms 0 and 999 map to 1 instead
 * of tripping the core's now_s == 0 guard.
 *
 * Pure: no IO, allocation or wall clock; all state lives in ctx.
 */

#ifndef IEMS_PF_STRATEGY_H
#define IEMS_PF_STRATEGY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_pf_core.h"
#include "iems_strategy_port.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    iems_pf_core_state_t core;
    iems_pf_core_cfg_t core_cfg;
    iems_pf_cfg_t decision_cfg_cache;
    bool have_cfg;
    bool enabled; /* v3 EnPFCtrl */
    double q_avail_kvar;
    const iems_pf_alloc_unit_t *units; /* unit_count entries, caller-owned */
    size_t unit_count;
    iems_pf_alloc_out_t *out_units; /* unit_count entries, caller-owned */
    bool last_committed;            /* the core dispatched this tick */
    size_t last_out_count;          /* entries copied this tick, 0 otherwise */
    bool stepped;                   /* adapter-owned: the core has advanced once */
    uint64_t last_step_ms;          /* adapter-owned: clock of the last advance */
} iems_pf_strategy_ctx_t;

/* Returns the process-wide static PF strategy handle with self = ctx. */
const iems_strategy_t *iems_pf_strategy(iems_pf_strategy_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_STRATEGY_H */
