/**
 * @file iems_pf_core.c
 * @brief P5-03c: pure per-tick PF composition of the decision state machine,
 * the RUNNING cycle and the FAULT ramp.
 */

#include "iems_pf_core.h"

#include <math.h>

#include "iems_pf_fault.h"

static bool input_numeric_valid(const iems_pf_core_input_t *in) {
    return isfinite(in->p_kw) && isfinite(in->q_kvar) && isfinite(in->pf) &&
           isfinite(in->q_avail_kvar);
}

static iems_pf_core_decision_t bad_config(const iems_pf_core_state_t *saved) {
    iems_pf_core_decision_t d = {0};
    d.verdict = IEMS_PF_CYCLE_BAD_CONFIG;
    if (saved) {
        d.status = saved->decision.state;
        d.next_state = *saved;
    }
    return d;
}

static bool units_ready(const iems_pf_core_input_t *in) {
    return in->units && in->out_units && in->unit_count > 0 &&
           in->unit_count <= IEMS_PF_ALLOC_MAX_UNITS;
}

/* Fold one RUNNING cycle verdict into the core decision. Returns false for a
 * verdict a running cycle never produces; the caller then rolls back. */
static bool running_verdict_apply(const iems_pf_cycle_decision_t *cycle, size_t unit_count,
                                  uint64_t now_ms, iems_pf_core_decision_t *d,
                                  iems_pf_core_state_t *cur) {
    d->status = IEMS_PF_STATE_RUNNING;
    switch (cycle->verdict) {
        case IEMS_PF_CYCLE_DISPATCH:
        case IEMS_PF_CYCLE_BACKOFF:
            d->verdict = cycle->verdict;
            d->q_target_kvar = cycle->q_cmd_model;
            d->committed = cycle->committed;
            d->out_count = unit_count;
            return true;
        case IEMS_PF_CYCLE_HOLD:
        case IEMS_PF_CYCLE_WAIT:
        case IEMS_PF_CYCLE_NO_DISPATCH:
            d->verdict = cycle->verdict;
            d->q_target_kvar = cycle->q_cmd_model;
            return true;
        case IEMS_PF_CYCLE_STANDBY:
            d->verdict = cycle->verdict;
            d->status = IEMS_PF_STATE_STANDBY;
            d->q_target_kvar = cycle->q_cmd_model;
            cur->decision.state = IEMS_PF_STATE_STANDBY;
            cur->decision.timer = 0u;
            if (cycle->standby_overshoot) {
                /* v3 :866-867: the overshoot exit arms the 5 s backoff. */
                d->reason = IEMS_PF_REASON_OVERSHOOT_STANDBY;
                cur->decision.standby_settle_ms =
                    now_ms == UINT64_MAX ? UINT64_MAX : now_ms + 1u;
            } else {
                cur->decision.standby_settle_ms = 0u;
            }
            return true;
        case IEMS_PF_CYCLE_FAULT:
            d->status = IEMS_PF_STATE_FAULT;
            d->q_target_kvar = cycle->q_cmd_model;
            cur->decision.state = IEMS_PF_STATE_FAULT;
            return true;
        case IEMS_PF_CYCLE_INACTIVE:
        case IEMS_PF_CYCLE_BAD_CONFIG:
        default:
            return false;
    }
}

void iems_pf_core_reset_command(iems_pf_core_state_t *st) {
    if (!st) return;
    st->cycle.q_cmd_model = 0.0;
    st->cycle.q_last_cmd = 0.0;
    st->cycle.q_cmd_model_prev = 0.0;
    st->cycle.q_pcc_prev_eval = 0.0;
    st->cycle.overshoot.cross_count = 0;
    st->cycle.overshoot.q_need_prev = 0.0;
    st->cycle.gate.hold_since_s = 0;
    st->cycle.gate.settle_since_s = 0;
    st->cycle.gain_id_ready = false;
    st->cycle.skip_overshoot = false;
    /* v3 :976-977 clears both state-machine timers on a target change. */
    st->decision.timer = 0u;
    st->decision.standby_settle_ms = 0u;
}

iems_pf_core_decision_t iems_pf_core_step(iems_pf_core_state_t *st, const iems_pf_core_cfg_t *cfg,
                                          const iems_pf_core_input_t *in) {
    if (!st || !cfg || !in) return bad_config(st);
    const iems_pf_core_state_t saved = *st;
    if (in->now_s == 0 || !input_numeric_valid(in)) return bad_config(&saved);

    const iems_pf_status_t prev = saved.decision.state;
    iems_pf_input_t decision_in = {
        .now_ms = in->now_ms,
        .p_kw = in->p_kw,
        .q_kvar = in->q_kvar,
        .pf = in->pf,
        .meter_online = in->meter_online,
    };
    iems_pf_decision_t decision = iems_pf_evaluate(&cfg->decision, &saved.decision, &decision_in);
    if (decision.reason == IEMS_PF_REASON_BAD_CONFIG) return bad_config(&saved);

    iems_pf_core_state_t cur = saved;
    cur.decision = decision.next_state;

    /* The cycle gate owns the RUNNING exit: v3 :729-746 also needs a settled
     * output and a landing inside the band, which decision does not model. */
    iems_pf_status_t effective = decision.state;
    if (prev == IEMS_PF_STATE_RUNNING && decision.state == IEMS_PF_STATE_STANDBY &&
        decision.reason == IEMS_PF_REASON_IN_BAND) {
        effective = IEMS_PF_STATE_RUNNING;
        cur.decision.state = IEMS_PF_STATE_RUNNING;
    }

    /* A carried FAULT is sticky: v3 ramps the delivered command to zero before
     * it even looks at the recovery conditions (:897-930), so the decision's
     * FAULT_RECOVERED cannot leave FAULT on its own. */
    const bool fault_ramp = prev == IEMS_PF_STATE_FAULT;
    if (fault_ramp) {
        effective = IEMS_PF_STATE_FAULT;
        cur.decision.state = IEMS_PF_STATE_FAULT;
    }

    const bool low_power_ramp = effective == IEMS_PF_STATE_STANDBY &&
                                decision.reason == IEMS_PF_REASON_LOW_POWER &&
                                fabs(cur.cycle.q_cmd_model) > IEMS_PF_MIN_ABS_Q;
    if ((effective == IEMS_PF_STATE_RUNNING || (effective == IEMS_PF_STATE_FAULT && fault_ramp) ||
         low_power_ramp) &&
        !units_ready(in)) {
        return bad_config(&saved);
    }

    iems_pf_core_decision_t d = {0};
    d.reason = decision.reason;
    d.verdict = IEMS_PF_CYCLE_INACTIVE;

    switch (effective) {
        case IEMS_PF_STATE_DISABLED:
            /* Rule 3: a disabled or no-output tick clears the carried command,
             * so a re-enable cannot republish stale Q. */
            d.status = IEMS_PF_STATE_DISABLED;
            cur.cycle.q_cmd_model = 0.0;
            cur.cycle.q_last_cmd = 0.0;
            cur.decision.state = IEMS_PF_STATE_DISABLED;
            break;
        case IEMS_PF_STATE_STANDBY:
            d.status = IEMS_PF_STATE_STANDBY;
            cur.decision.state = IEMS_PF_STATE_STANDBY;
            if (decision.reason != IEMS_PF_REASON_LOW_POWER) {
                /* v3 :660-661: standby is the clean identification window.
                 * One settle sample per tick; the gain update only after the
                 * first RUNNING pair refresh, and it never refreshes the pair
                 * or q_load here. */
                iems_pf_settle_track(&cur.cycle.gain, in->q_kvar);
                if (cur.cycle.gain_id_ready) {
                    (void)iems_pf_gain_update(&cur.cycle.gain, cur.cycle.q_cmd_model,
                                              cur.cycle.q_cmd_model_prev, in->q_kvar,
                                              cur.cycle.q_pcc_prev_eval);
                }
                /* Hold the model command; q_last_cmd is telemetry only. */
                d.q_target_kvar = cur.cycle.q_cmd_model;
                break;
            }
            if (fabs(cur.cycle.q_cmd_model) <= IEMS_PF_MIN_ABS_Q) {
                cur.cycle.q_cmd_model = 0.0;
                cur.cycle.q_last_cmd = 0.0;
                d.q_target_kvar = 0.0;
                d.committed = true;
                break;
            }
            {
                /* Low P: ramp the still-delivered command down by half
                 * (v3 :611-627 STANDBY low-P -> pf_safe_ramp_down). */
                double q_cmd = iems_pf_apply_factor(cur.cycle.q_cmd_model, IEMS_PF_RAMP_DOWN);
                iems_pf_dispatch_result_t dispatch =
                    iems_pf_dispatch_plan(in->units, in->unit_count, &cur.cycle.gain, q_cmd,
                                          in->q_avail_kvar, in->out_units);
                if (dispatch.alloc_status == IEMS_PF_ALLOC_BAD_CONFIG) {
                    return bad_config(&saved);
                }
                if (dispatch.dispatch_ok == 0) {
                    /* Ramp delivery failed: keep the old feedback and publish
                     * its model command. */
                    d.q_target_kvar = cur.cycle.q_cmd_model;
                    break;
                }
                cur.cycle.q_cmd_model = dispatch.q_cmd_model;
                cur.cycle.q_last_cmd = dispatch.q_last_cmd;
                d.q_target_kvar = dispatch.q_cmd_model;
                d.committed = true;
                d.out_count = in->unit_count;
            }
            break;
        case IEMS_PF_STATE_FAULT: {
            d.status = IEMS_PF_STATE_FAULT;
            if (!fault_ramp) {
                /* v3 detects the fault and breaks out of the state switch;
                 * the ramp starts on the next tick. Entry publishes the held
                 * model command, not 0 (rule 5). */
                d.q_target_kvar = cur.cycle.q_cmd_model;
                cur.decision.state = IEMS_PF_STATE_FAULT;
                break;
            }
            iems_pf_fault_input_t fault_in = {
                .q_cmd_model = cur.cycle.q_cmd_model,
                .enabled = cfg->decision.en_pf_ctrl == 1,
                .meter_ok = in->meter_online,
                .pcs_ok = in->pcs_online,
            };
            iems_pf_fault_decision_t fault = iems_pf_fault_step(&fault_in);
            d.q_target_kvar = cur.cycle.q_cmd_model;
            if (fault.status == IEMS_PF_FAULT_BAD_CONFIG) return bad_config(&saved);
            if (fault.dispatch) {
                iems_pf_dispatch_result_t dispatch =
                    iems_pf_dispatch_plan(in->units, in->unit_count, &cur.cycle.gain, fault.q_cmd,
                                          in->q_avail_kvar, in->out_units);
                if (dispatch.alloc_status == IEMS_PF_ALLOC_BAD_CONFIG ||
                    dispatch.dispatch_ok == 0) {
                    break; /* old feedback kept; the next tick ramps from it again */
                }
                cur.cycle.q_cmd_model = dispatch.q_cmd_model;
                cur.cycle.q_last_cmd = dispatch.q_last_cmd;
                d.q_target_kvar = dispatch.q_cmd_model;
                d.committed = true;
                d.out_count = in->unit_count;
                break;
            }
            cur.cycle.q_cmd_model = 0.0;
            cur.cycle.q_last_cmd = 0.0;
            d.q_target_kvar = 0.0;
            d.committed = true;
            if (fault.status == IEMS_PF_FAULT_RECOVERED) {
                d.status = IEMS_PF_STATE_STANDBY;
                cur.decision.state = IEMS_PF_STATE_STANDBY;
            } else if (fault.status == IEMS_PF_FAULT_DISABLED) {
                d.status = IEMS_PF_STATE_DISABLED;
                cur.decision.state = IEMS_PF_STATE_DISABLED;
            }
            break;
        }
        case IEMS_PF_STATE_RUNNING: {
            if (prev != IEMS_PF_STATE_RUNNING) {
                iems_pf_cycle_on_enter(&cur.cycle, in->q_kvar, cur.cycle.q_last_cmd);
            }
            iems_pf_cycle_input_t cycle_in = {
                .running = true,
                .now_s = in->now_s,
                .p_kw = in->p_kw,
                .q_kvar = in->q_kvar,
                .pf = in->pf,
                .q_pcc = in->q_kvar,
                .q_avail_kvar = in->q_avail_kvar,
                .units = in->units,
                .unit_count = in->unit_count,
                .out_units = in->out_units,
            };
            iems_pf_cycle_decision_t cycle = iems_pf_cycle_step(&cur.cycle, &cfg->cycle, &cycle_in);
            if (cycle.verdict == IEMS_PF_CYCLE_BAD_CONFIG) return bad_config(&saved);
            cur.cycle = cycle.next_state;
            if (!running_verdict_apply(&cycle, in->unit_count, in->now_ms, &d, &cur)) {
                return bad_config(&saved);
            }
            break;
        }
        default:
            return bad_config(&saved);
    }

    d.q_cmd_model = cur.cycle.q_cmd_model;
    d.q_last_cmd = cur.cycle.q_last_cmd;
    d.next_state = cur;
    *st = cur;
    return d;
}
