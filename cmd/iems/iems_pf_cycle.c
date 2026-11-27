/**
 * @file iems_pf_cycle.c
 * @brief P5-03c: one pure PF RUNNING cycle composed from the migrated modules.
 */

#include "iems_pf_cycle.h"

#include <math.h>

static bool input_numeric_valid(const iems_pf_cycle_input_t *in) {
    return isfinite(in->p_kw) && isfinite(in->q_kvar) && isfinite(in->pf) && isfinite(in->q_pcc) &&
           isfinite(in->q_avail_kvar);
}

static iems_pf_cycle_decision_t bad_config(const iems_pf_cycle_state_t *st) {
    iems_pf_cycle_decision_t d = {0};
    d.verdict = IEMS_PF_CYCLE_BAD_CONFIG;
    if (st) {
        d.q_cmd_model = st->q_cmd_model;
        d.q_last_cmd = st->q_last_cmd;
        d.next_state = *st;
    }
    return d;
}

static iems_pf_cycle_decision_t finish(iems_pf_cycle_decision_t d,
                                       const iems_pf_cycle_state_t *st) {
    d.q_cmd_model = st->q_cmd_model;
    d.q_last_cmd = st->q_last_cmd;
    d.next_state = *st;
    return d;
}

static bool landing_in_band(const iems_pf_cycle_state_t *st, const iems_pf_cycle_input_t *in,
                            const iems_pf_target_t *target) {
    double landing = iems_pf_predict_landing(&st->gain, in->q_pcc, st->q_last_cmd, st->q_cmd_model,
                                             target->sigma);
    return landing >= target->q_band_lo && landing <= target->q_band_hi;
}

void iems_pf_cycle_on_enter(iems_pf_cycle_state_t *st, double q_pcc, double q_last_cmd) {
    if (!st) return;
    st->skip_overshoot = true;
    st->overshoot.cross_count = 0;
    st->overshoot.q_need_prev = 0.0;
    st->gate.hold_since_s = 0;
    st->gate.settle_since_s = 0;
    st->q_load_estimate = q_pcc + q_last_cmd;
}

iems_pf_cycle_decision_t iems_pf_cycle_step(iems_pf_cycle_state_t *st,
                                            const iems_pf_cycle_cfg_t *cfg,
                                            const iems_pf_cycle_input_t *in) {
    if (!st || !cfg || !in) return bad_config(st);

    iems_pf_cycle_decision_t d = finish((iems_pf_cycle_decision_t){0}, st);
    d.verdict = IEMS_PF_CYCLE_INACTIVE;
    if (!in->running) return d;

    if (in->now_s == 0 || !in->units || !in->out_units || in->unit_count == 0 ||
        in->unit_count > IEMS_PF_ALLOC_MAX_UNITS || !input_numeric_valid(in)) {
        return bad_config(st);
    }

    const iems_pf_cycle_state_t saved = *st;

    iems_pf_cfg_t pf_cfg = {0};
    pf_cfg.pf_target = cfg->safety.pf_target;
    pf_cfg.pf_deadband = cfg->safety.pf_deadband;
    iems_pf_input_t pf_in = {
        .p_kw = in->p_kw, .q_kvar = in->q_kvar, .pf = in->pf, .meter_online = true};
    d.target = iems_pf_target_calculate(&pf_cfg, &pf_in);
    if (!d.target.valid) {
        *st = saved;
        return bad_config(&saved);
    }

    iems_pf_settle_track(&st->gain, in->q_pcc);

    iems_pf_gate_input_t gate_in = {
        .in_band = fabs(in->q_kvar * d.target.sigma) <= d.target.qt,
        .over_compensated =
            iems_pf_over_compensated(in->pf, cfg->safety.pf_target, cfg->safety.pf_deadband),
        .settled = iems_pf_settled(&st->gain),
        .landing_in_band = landing_in_band(st, in, &d.target),
        .q_cmd_model = st->q_cmd_model,
        .now_s = in->now_s,
    };
    iems_pf_gate_decision_t gate = iems_pf_gate_step(&cfg->gate, &st->gate, &gate_in);
    st->gate = gate.next_state;
    switch (gate.action) {
        case IEMS_PF_GATE_TO_STANDBY:
            st->q_load_estimate = in->q_pcc + st->q_last_cmd; /* v3 :734 */
            d.verdict = IEMS_PF_CYCLE_STANDBY;
            return finish(d, st);
        case IEMS_PF_GATE_HOLD:
            d.verdict = IEMS_PF_CYCLE_HOLD;
            return finish(d, st);
        case IEMS_PF_GATE_WAIT_SETTLE:
            d.verdict = IEMS_PF_CYCLE_WAIT;
            return finish(d, st);
        case IEMS_PF_GATE_BAD_CONFIG:
            *st = saved;
            return bad_config(&saved);
        case IEMS_PF_GATE_PROCEED:
            break;
    }

    st->q_load_estimate = in->q_pcc + st->q_last_cmd;

    bool id_updated =
        st->gain_id_ready && iems_pf_gain_update(&st->gain, st->q_cmd_model, st->q_cmd_model_prev,
                                                 in->q_pcc, st->q_pcc_prev_eval);

    iems_pf_safety_sample_t sample = {
        .running = true,
        .pf = in->pf,
        .q_cmd_model = st->q_cmd_model,
        .q_cmd_model_prev = st->q_cmd_model_prev,
        .q_pcc = in->q_pcc,
        .q_pcc_prev = st->q_pcc_prev_eval,
        .id_updated = id_updated,
        .now_s = in->now_s,
        .last_dispatch_s = 0, /* the gate owns hold; keeps safety's hold branch off */
    };
    /* The gate owns hold. Feed its window to the safety step so one field is
     * the single source; saturate an oversized gate window so the safety
     * config check still rejects it instead of wrapping. */
    iems_pf_safety_cfg_t safety_cfg = cfg->safety;
    safety_cfg.hold_s = cfg->gate.hold_s > UINT32_MAX ? UINT32_MAX : (uint32_t)cfg->gate.hold_s;
    iems_pf_safety_decision_t safety = iems_pf_safety_step(&st->safety, &safety_cfg, &sample);
    d.safety_action = safety.action;
    if (safety.action == IEMS_PF_SAFETY_BAD_CONFIG) {
        *st = saved;
        return bad_config(&saved);
    }
    if (safety.action == IEMS_PF_SAFETY_FAULT) {
        d.verdict = IEMS_PF_CYCLE_FAULT; /* v3 :788 breaks before the pair refresh */
        return finish(d, st);
    }

    if (iems_pf_pair_should_update(id_updated, st->q_cmd_model, st->q_cmd_model_prev)) {
        st->q_cmd_model_prev = st->q_cmd_model;
        st->q_pcc_prev_eval = in->q_pcc;
    }
    st->gain_id_ready = true;

    if (safety.action == IEMS_PF_SAFETY_BACKOFF) {
        iems_pf_overshoot_step(&st->overshoot, d.target.q_target, in->q_pcc, true);
        iems_pf_dispatch_result_t dispatch =
            iems_pf_dispatch_plan(in->units, in->unit_count, &st->gain, safety.q_cmd_next,
                                  in->q_avail_kvar, in->out_units);
        d.alloc_status = dispatch.alloc_status;
        if (dispatch.alloc_status == IEMS_PF_ALLOC_BAD_CONFIG) {
            *st = saved;
            return bad_config(&saved);
        }
        if (dispatch.dispatch_ok == 0) {
            d.verdict = IEMS_PF_CYCLE_NO_DISPATCH; /* v3 :816, never a fault */
            return finish(d, st);
        }
        st->q_cmd_model = dispatch.q_cmd_model;
        st->q_last_cmd = dispatch.q_last_cmd;
        st->gate.hold_since_s = in->now_s;
        d.verdict = IEMS_PF_CYCLE_BACKOFF;
        d.committed = true;
        return finish(d, st);
    }

    iems_pf_command_input_t command_in = {
        .q_load_estimate = st->q_load_estimate,
        .q_target = d.target.q_target,
        .q_pcc = in->q_pcc,
        .pf_pcc = in->pf,
        .pf_target = cfg->safety.pf_target,
        .q_cmd_model_prev = st->q_cmd_model,
        .q_avail_kvar = in->q_avail_kvar,
        .noresp_count = safety.noresp_count,
    };
    iems_pf_command_t command = iems_pf_command_plan(&cfg->command, &st->gain, &command_in);
    if (!command.valid) {
        *st = saved;
        return bad_config(&saved);
    }

    iems_pf_overshoot_result_t overshoot =
        iems_pf_overshoot_step(&st->overshoot, d.target.q_target, in->q_pcc, st->skip_overshoot);
    if (overshoot.standby) {
        st->gate.hold_since_s = 0;
        st->gate.settle_since_s = 0;
        d.standby_overshoot = true;
        d.verdict = IEMS_PF_CYCLE_STANDBY;
        return finish(d, st);
    }

    iems_pf_dispatch_result_t dispatch = iems_pf_dispatch_plan(
        in->units, in->unit_count, &st->gain, command.q_cmd, in->q_avail_kvar, in->out_units);
    d.alloc_status = dispatch.alloc_status;
    if (dispatch.alloc_status == IEMS_PF_ALLOC_BAD_CONFIG) {
        *st = saved;
        return bad_config(&saved);
    }
    if (dispatch.dispatch_ok == 0) {
        d.verdict = IEMS_PF_CYCLE_FAULT; /* old feedback kept for the FAULT ramp-down */
        return finish(d, st);
    }
    st->q_cmd_model = dispatch.q_cmd_model;
    st->q_last_cmd = dispatch.q_last_cmd;
    st->gate.hold_since_s = in->now_s;
    st->skip_overshoot = false;
    d.verdict = IEMS_PF_CYCLE_DISPATCH;
    d.committed = true;
    return finish(d, st);
}
