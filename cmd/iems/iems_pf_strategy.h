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
 * feedback derate 0.30, gate hold = the mapped hold and settle max 15 s. A
 * mapped cfg change rebuilds the core cfg but keeps the core state, matching
 * v3's reload (the PF state machine survives a config reload).
 *
 * Boundary fallbacks (v3 pf_load_config, strategy_pf_ctrl.c:97-118): a finite
 * out-of-range port value becomes the v3 default instead of BAD_CONFIG.
 * deadband outside [0.02-1e-6, 0.2+1e-6] -> 0.02; hold_s outside [1, 30] -> 3;
 * cycle_s outside [1, 10] -> 1; start_delay_s outside [0, 60] -> 2; p_min_kw
 * <= 0 -> 2.5. A non-finite pf_target/deadband/p_min_kw stays BAD_CONFIG.
 *
 * Pacing (v3 sleeps control_cycle_s between state-machine runs): the adapter
 * advances the core only when !ctx->stepped, or when the port clock did not
 * go backwards and now - last_step_ms >= cycle_s*1000. On a non-advancing
 * beat it does not call the core and does not touch the core or last_step_ms:
 * the output is IDLE with no bits when the core is DISABLED, otherwise OK with
 * PCS_Q = the held model command ctx->core.cycle.q_cmd_model and reason
 * "pf:hold". The strategy handle's period_ms 1000 is metadata only; the port
 * cfg cycle_s is authoritative. ctx->stepped and ctx->last_step_ms are
 * adapter-owned; the caller only zero-initializes the ctx.
 *
 * Target reset (PF-fix-B rule 1, v3 :967-990): the adapter caches the
 * fallback-applied pf_target the core sees (|x| < 0.8 or > 1.0 ->
 * sign*0.97). A change > 0.001 arms pending_target_reset; the next core beat
 * calls iems_pf_core_reset_command() and republishes 0 as OK with PCS_Q,
 * reason "pf:target-reset", committed false and out_count 0. The beat after
 * re-decides on the new target. A hold beat between the change and that beat
 * still republishes the old command. Other cfg fields rebuild the derived
 * cfg without a reset. last_target, have_target and pending_target_reset are
 * adapter-owned; the caller only zero-initializes them. A pending reset on a
 * DISABLED core is consumed as IDLE with no bits, because nothing is carried.
 *
 * Disable (v3 thread :1052-1058): !auto_mode or ctx->enabled false parks the
 * decision state DISABLED and clears ctx->core.cycle.q_cmd_model/q_last_cmd,
 * so a re-enable starts from zero. The core DISABLED branch does the same for
 * reactive_mode == 0.
 *
 * Consumer contract, every tick before step: fill ctx->units (unit_count
 * entries), ctx->out_units (the same length, caller-owned) and
 * ctx->q_avail_kvar. The adapter runs the core on a stack shadow out array and
 * copies it into ctx->out_units only when the core dispatched, so a held,
 * failed or zero-commit tick leaves the consumer array untouched.
 * ctx->last_committed and ctx->last_out_count report that tick and are cleared
 * at step entry (after self is known), including BAD_CONFIG and early returns.
 *
 * Output: BAD_CONFIG on a bad port input, a non-finite mapped cfg field
 * (pf_target, deadband, p_min_kw) or a core config failure; IDLE when not
 * auto_mode, ctx->enabled is false, or the core is DISABLED; otherwise OK with
 * PCS_Q as the only bit, pcs_q_kvar = the core's q_target (the model command,
 * not the delivery estimate) and reason "pf:running", "pf:standby",
 * "pf:fault", "pf:hold" from the core status or the paced beat, or
 * "pf:target-reset" on the reset beat. It never writes the P, PV, PF or EV
 * bits.
 *
 * FAULT recovery reads in->system.any_pcs_online (at least one PCS usable),
 * never all_online, so one offline PCS cannot hold PF in FAULT.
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
    double last_target;             /* adapter-owned: last effective pf_target */
    bool have_target;               /* adapter-owned: last_target is valid */
    bool pending_target_reset;      /* adapter-owned: reset at the next core beat */
} iems_pf_strategy_ctx_t;

/* Returns the process-wide static PF strategy handle with self = ctx. */
const iems_strategy_t *iems_pf_strategy(iems_pf_strategy_ctx_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_STRATEGY_H */
