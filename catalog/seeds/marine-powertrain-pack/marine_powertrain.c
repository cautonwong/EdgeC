/* marine-powertrain-pack seed: vessel propulsion powertrain condition
 * monitoring pure decision core. See marine_powertrain.h for the contract.
 *
 * Pipeline (all validation is fail-closed):
 *   1. config validation (NULL / non-finite / threshold inversion /
 *      hysteresis leaving no OK band / ring capacity out of 1..128)
 *   2. state validation (initialised magic, ring/event indices, finite
 *      non-negative time, latched states in range)
 *   3. input validation (quality, finite, age/stale, range, dt, link flag)
 *   4. update per-parameter alarm states with dual-threshold hysteresis
 *   5. derive worst parameter / global alarm level
 *   6. if north link is down, append a summary record to the caller-owned
 *      ring (overwrite oldest and count dropped when full)
 *   7. append black-box events (link edge, then alarm transition) with
 *      payload + CRC first, commit flag last
 *   8. publish decision and caller-owned next_state
 *
 * Invalid ticks preserve latched parameter states, now_s, ring contents and
 * dropped counters; they only append a DATA_INVALID event on the
 * valid->invalid edge (black-box record, not hysteresis pollution).
 */
#include "marine_powertrain.h"

#include <math.h>
#include <string.h>

const marine_pt_config_t marine_pt_default_config = {
    .rpm_warn = 1800.0,
    .rpm_crit = 2400.0,
    .rpm_hyst = 100.0,
    .max_rpm = 10000.0,
    .torque_warn = 85.0,
    .torque_crit = 95.0,
    .torque_hyst = 5.0,
    .max_torque_pct = 100.0,
    .coolant_warn = 90.0,
    .coolant_crit = 100.0,
    .coolant_hyst = 3.0,
    .min_coolant_c = -40.0,
    .max_coolant_c = 150.0,
    .oil_crit_kpa = 200.0,
    .oil_warn_kpa = 350.0,
    .oil_hyst_kpa = 30.0,
    .min_oil_kpa = 0.0,
    .max_oil_kpa = 1000.0,
    .max_age_s = 60.0,
    .max_dt_s = 3600.0,
    .ring_capacity = MARINE_PT_RING_MAX
};

static bool finite_all_config(const marine_pt_config_t *cfg) {
    return isfinite(cfg->rpm_warn) && isfinite(cfg->rpm_crit) &&
           isfinite(cfg->rpm_hyst) && isfinite(cfg->max_rpm) &&
           isfinite(cfg->torque_warn) && isfinite(cfg->torque_crit) &&
           isfinite(cfg->torque_hyst) && isfinite(cfg->max_torque_pct) &&
           isfinite(cfg->coolant_warn) && isfinite(cfg->coolant_crit) &&
           isfinite(cfg->coolant_hyst) && isfinite(cfg->min_coolant_c) &&
           isfinite(cfg->max_coolant_c) && isfinite(cfg->oil_crit_kpa) &&
           isfinite(cfg->oil_warn_kpa) && isfinite(cfg->oil_hyst_kpa) &&
           isfinite(cfg->min_oil_kpa) && isfinite(cfg->max_oil_kpa) &&
           isfinite(cfg->max_age_s) && isfinite(cfg->max_dt_s);
}

bool marine_pt_config_valid(const marine_pt_config_t *cfg) {
    if (!cfg || !finite_all_config(cfg)) return false;

    if (!(cfg->max_rpm > 0.0)) return false;
    if (cfg->rpm_hyst < 0.0) return false;
    if (!(cfg->rpm_warn > 0.0)) return false;
    if (!(cfg->rpm_crit > cfg->rpm_warn)) return false;
    if (cfg->rpm_crit > cfg->max_rpm) return false;
    /* Reject hysteresis so wide that no OK region exists on the low side. */
    if (!(cfg->rpm_warn > cfg->rpm_hyst)) return false;

    if (!(cfg->max_torque_pct > 0.0)) return false;
    if (cfg->torque_hyst < 0.0) return false;
    if (!(cfg->torque_warn > 0.0)) return false;
    if (!(cfg->torque_crit > cfg->torque_warn)) return false;
    if (cfg->torque_crit > cfg->max_torque_pct) return false;
    if (!(cfg->torque_warn > cfg->torque_hyst)) return false;

    if (!(cfg->min_coolant_c < cfg->max_coolant_c)) return false;
    if (cfg->coolant_hyst < 0.0) return false;
    if (!(cfg->coolant_crit > cfg->coolant_warn)) return false;
    if (cfg->coolant_crit > cfg->max_coolant_c) return false;
    if (!(cfg->coolant_warn - cfg->coolant_hyst > cfg->min_coolant_c)) {
        return false;
    }

    if (cfg->min_oil_kpa < 0.0) return false;
    if (!(cfg->max_oil_kpa > cfg->min_oil_kpa)) return false;
    if (cfg->oil_hyst_kpa < 0.0) return false;
    if (cfg->oil_crit_kpa < cfg->min_oil_kpa) return false;
    if (!(cfg->oil_warn_kpa > cfg->oil_crit_kpa)) return false;
    if (!(cfg->oil_warn_kpa + cfg->oil_hyst_kpa < cfg->max_oil_kpa)) {
        return false;
    }

    if (!(cfg->max_age_s > 0.0)) return false;
    if (!(cfg->max_dt_s > 0.0)) return false;
    if (cfg->ring_capacity < 1u ||
        cfg->ring_capacity > MARINE_PT_RING_MAX) {
        return false;
    }
    return true;
}

void marine_pt_state_init(marine_pt_state_t *state) {
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->magic = MARINE_PT_STATE_MAGIC;
    state->last_link_up = true;
    state->last_alarm = MARINE_PT_ALARM_OK;
}

static bool param_state_in_range(unsigned value) { return value <= 2u; }

bool marine_pt_state_valid(const marine_pt_config_t *cfg,
                           const marine_pt_state_t *state) {
    if (!cfg || !state) return false;
    if (state->magic != MARINE_PT_STATE_MAGIC) return false;
    if (!isfinite(state->now_s) || state->now_s < 0.0) return false;
    if (!param_state_in_range((unsigned)state->rpm_state) ||
        !param_state_in_range((unsigned)state->torque_state) ||
        !param_state_in_range((unsigned)state->coolant_state) ||
        !param_state_in_range((unsigned)state->oil_state)) {
        return false;
    }
    if (state->last_alarm < MARINE_PT_ALARM_OK ||
        state->last_alarm > MARINE_PT_ALARM_CRITICAL) {
        return false;
    }
    if (state->ring_cap > MARINE_PT_RING_MAX) return false;
    if (state->ring_cap != 0u &&
        state->ring_cap != cfg->ring_capacity) {
        return false;
    }
    if (state->ring_count > state->ring_cap) return false;
    if (state->ring_cap == 0u) {
        if (state->ring_head != 0u || state->ring_count != 0u) return false;
    } else if (state->ring_head >= state->ring_cap) {
        return false;
    }
    if (state->record_seq < state->ring_count) return false;
    if (state->dropped > state->record_seq) return false;
    if (state->record_seq < state->dropped + state->ring_count) return false;
    if (state->event_head >= MARINE_PT_EVENT_SLOTS) return false;
    if (state->event_count < state->event_head) return false;
    return true;
}

const char *marine_pt_alarm_name(marine_pt_alarm_t alarm) {
    switch (alarm) {
    case MARINE_PT_ALARM_OK: return "ok";
    case MARINE_PT_ALARM_WARN: return "warn";
    case MARINE_PT_ALARM_CRITICAL: return "critical";
    case MARINE_PT_ALARM_DATA_INVALID: return "data_invalid";
    }
    return "data_invalid";
}

const char *marine_pt_param_state_name(marine_pt_param_state_t state) {
    switch (state) {
    case MARINE_PT_STATE_OK: return "ok";
    case MARINE_PT_STATE_WARN: return "warn";
    case MARINE_PT_STATE_CRITICAL: return "critical";
    }
    return "ok";
}

const char *marine_pt_param_name(marine_pt_param_t param) {
    switch (param) {
    case MARINE_PT_PARAM_NONE: return "none";
    case MARINE_PT_PARAM_RPM: return "rpm";
    case MARINE_PT_PARAM_TORQUE: return "torque";
    case MARINE_PT_PARAM_COOLANT: return "coolant";
    case MARINE_PT_PARAM_OIL: return "oil";
    }
    return "none";
}

const char *marine_pt_event_type_name(marine_pt_event_type_t type) {
    switch (type) {
    case MARINE_PT_EVENT_NONE: return "none";
    case MARINE_PT_EVENT_ALARM_CHANGE: return "alarm_change";
    case MARINE_PT_EVENT_LINK_DOWN: return "link_down";
    case MARINE_PT_EVENT_LINK_UP: return "link_up";
    case MARINE_PT_EVENT_DATA_INVALID: return "data_invalid";
    }
    return "none";
}

const char *marine_pt_reason_name(marine_pt_reason_t reason) {
    switch (reason) {
    case MARINE_PT_REASON_OK: return "ok";
    case MARINE_PT_REASON_QUALITY: return "quality_bad";
    case MARINE_PT_REASON_STALE: return "stale";
    case MARINE_PT_REASON_RANGE: return "range_invalid";
    case MARINE_PT_REASON_CONFIG: return "config_invalid";
    case MARINE_PT_REASON_ARG: return "arg_invalid";
    }
    return "arg_invalid";
}

static uint16_t crc16_ccitt_false(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void put_u64_le(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)((v >> (8 * i)) & 0xFFu);
    }
}

uint16_t marine_pt_event_crc16(const marine_pt_event_t *event) {
    if (!event) return 0u;
    uint8_t buf[23];
    put_u32_le(buf, event->seq);
    uint64_t bits = 0;
    memcpy(&bits, &event->ts_s, sizeof(bits));
    put_u64_le(buf + 4, bits);
    buf[12] = event->type;
    buf[13] = event->alarm;
    buf[14] = event->param;
    bits = 0;
    memcpy(&bits, &event->value, sizeof(bits));
    put_u64_le(buf + 15, bits);
    return crc16_ccitt_false(buf, sizeof(buf));
}

/* Atomic-ish append model: write payload + CRC into the slot first with
 * committed=false, then set committed=true last. A torn slot (commit clear
 * or CRC mismatch) is rejected by marine_pt_event_read(). */
static void event_append(marine_pt_state_t *st, marine_pt_event_type_t type,
                         uint8_t alarm, uint8_t param, double value) {
    uint32_t slot_index = st->event_head % MARINE_PT_EVENT_SLOTS;
    marine_pt_event_slot_t *slot = &st->events[slot_index];
    memset(slot, 0, sizeof(*slot));
    st->event_count++;
    slot->event.seq = st->event_count;
    slot->event.ts_s = st->now_s;
    slot->event.type = (uint8_t)type;
    slot->event.alarm = alarm;
    slot->event.param = param;
    slot->event.reserved = 0;
    slot->event.value = value;
    slot->crc16 = marine_pt_event_crc16(&slot->event);
    slot->committed = false; /* payload + CRC phase */
    slot->committed = true;  /* commit phase */
    st->event_head = (slot_index + 1u) % MARINE_PT_EVENT_SLOTS;
}

bool marine_pt_event_read(const marine_pt_state_t *state, unsigned slot,
                          marine_pt_event_t *out) {
    if (!state || !out) return false;
    if (state->magic != MARINE_PT_STATE_MAGIC) return false;
    if (slot >= MARINE_PT_EVENT_SLOTS) return false;
    const marine_pt_event_slot_t *entry = &state->events[slot];
    if (!entry->committed) return false; /* half-written: not landed */
    if (entry->event.seq == 0u) return false;
    if (entry->crc16 != marine_pt_event_crc16(&entry->event)) return false;
    *out = entry->event;
    return true;
}

bool marine_pt_ring_drain(marine_pt_state_t *state, marine_pt_record_t *out) {
    if (!state || !out) return false;
    if (state->magic != MARINE_PT_STATE_MAGIC) return false;
    if (state->ring_cap < 1u || state->ring_cap > MARINE_PT_RING_MAX) {
        return false;
    }
    if (state->ring_head >= state->ring_cap) return false;
    if (state->ring_count > state->ring_cap) return false;
    if (state->ring_count == 0u) return false;
    *out = state->ring[state->ring_head];
    state->ring_head = (state->ring_head + 1u) % state->ring_cap;
    state->ring_count--;
    return true;
}

static marine_pt_param_state_t high_direction_level(double value,
                                                    double warn,
                                                    double crit,
                                                    double hyst,
                                                    marine_pt_param_state_t prev) {
    if (value >= crit) return MARINE_PT_STATE_CRITICAL;
    if (prev == MARINE_PT_STATE_CRITICAL && value >= crit - hyst) {
        return MARINE_PT_STATE_CRITICAL;
    }
    if (value >= warn) return MARINE_PT_STATE_WARN;
    if (prev >= MARINE_PT_STATE_WARN && value >= warn - hyst) {
        return MARINE_PT_STATE_WARN;
    }
    return MARINE_PT_STATE_OK;
}

static marine_pt_param_state_t low_direction_level(double value,
                                                   double warn,
                                                   double crit,
                                                   double hyst,
                                                   marine_pt_param_state_t prev) {
    if (value <= crit) return MARINE_PT_STATE_CRITICAL;
    if (prev == MARINE_PT_STATE_CRITICAL && value <= crit + hyst) {
        return MARINE_PT_STATE_CRITICAL;
    }
    if (value <= warn) return MARINE_PT_STATE_WARN;
    if (prev >= MARINE_PT_STATE_WARN && value <= warn + hyst) {
        return MARINE_PT_STATE_WARN;
    }
    return MARINE_PT_STATE_OK;
}

/* Worst parameter with fixed precedence rpm > torque > coolant > oil. */
static marine_pt_param_t worst_of(marine_pt_param_state_t rpm,
                                  marine_pt_param_state_t torque,
                                  marine_pt_param_state_t coolant,
                                  marine_pt_param_state_t oil) {
    marine_pt_param_state_t worst = rpm;
    marine_pt_param_t param = MARINE_PT_PARAM_RPM;
    if (torque > worst) {
        worst = torque;
        param = MARINE_PT_PARAM_TORQUE;
    }
    if (coolant > worst) {
        worst = coolant;
        param = MARINE_PT_PARAM_COOLANT;
    }
    if (oil > worst) {
        worst = oil;
        param = MARINE_PT_PARAM_OIL;
    }
    return worst == MARINE_PT_STATE_OK ? MARINE_PT_PARAM_NONE : param;
}

static marine_pt_param_state_t worst_state_of(marine_pt_param_state_t rpm,
                                              marine_pt_param_state_t torque,
                                              marine_pt_param_state_t coolant,
                                              marine_pt_param_state_t oil) {
    marine_pt_param_state_t worst = rpm;
    if (torque > worst) worst = torque;
    if (coolant > worst) worst = coolant;
    if (oil > worst) worst = oil;
    return worst;
}

static marine_pt_decision_t fail_closed(const marine_pt_config_t *cfg,
                                        const marine_pt_state_t *state,
                                        marine_pt_reason_t reason) {
    marine_pt_decision_t d;
    memset(&d, 0, sizeof(d));
    d.alarm_level = MARINE_PT_ALARM_DATA_INVALID;
    d.valid = false;
    d.reason = reason;
    d.worst_param = MARINE_PT_PARAM_NONE;
    if (state) d.next_state = *state;

    /* Preserve latched outputs/state only when the state itself is valid
     * under a valid config. Config/argument faults report clean defaults. */
    bool preserve = cfg && state && marine_pt_config_valid(cfg) &&
                    marine_pt_state_valid(cfg, state);
    if (!preserve) return d;

    d.rpm_state = state->rpm_state;
    d.torque_state = state->torque_state;
    d.coolant_state = state->coolant_state;
    d.oil_state = state->oil_state;
    d.worst_param = worst_of(state->rpm_state, state->torque_state,
                             state->coolant_state, state->oil_state);
    d.backlog = state->ring_count;
    d.dropped = state->dropped;
    d.event_count = state->event_count;

    /* Black-box runtime data-invalid edges (quality/stale/range) only;
     * repeated invalid ticks do not add events and never touch
     * hysteresis/ring/time state. Config/argument faults are programming
     * errors, not vehicle events, so they are not black-boxed. */
    bool data_fault = reason == MARINE_PT_REASON_QUALITY ||
                      reason == MARINE_PT_REASON_STALE ||
                      reason == MARINE_PT_REASON_RANGE;
    if (data_fault && !state->last_invalid) {
        event_append(&d.next_state, MARINE_PT_EVENT_DATA_INVALID,
                     (uint8_t)MARINE_PT_ALARM_DATA_INVALID,
                     (uint8_t)MARINE_PT_PARAM_NONE, 0.0);
        d.next_state.last_invalid = true;
        d.event_count = d.next_state.event_count;
    }
    return d;
}

static bool input_finite(const marine_pt_input_t *in) {
    return isfinite(in->engine_rpm) && isfinite(in->torque_pct) &&
           isfinite(in->coolant_temp_c) && isfinite(in->oil_press_kpa) &&
           isfinite(in->link_up) && isfinite(in->dt_s) &&
           isfinite(in->data_age_s);
}

static marine_pt_reason_t validate_input(const marine_pt_config_t *cfg,
                                         const marine_pt_input_t *in) {
    if (!in->quality_good) return MARINE_PT_REASON_QUALITY;
    if (!input_finite(in)) return MARINE_PT_REASON_RANGE;
    if (in->data_age_s < 0.0) return MARINE_PT_REASON_RANGE;
    if (in->data_age_s > cfg->max_age_s) return MARINE_PT_REASON_STALE;
    if (in->engine_rpm < 0.0 || in->engine_rpm > cfg->max_rpm) {
        return MARINE_PT_REASON_RANGE;
    }
    if (in->torque_pct < 0.0 || in->torque_pct > cfg->max_torque_pct) {
        return MARINE_PT_REASON_RANGE;
    }
    if (in->coolant_temp_c < cfg->min_coolant_c ||
        in->coolant_temp_c > cfg->max_coolant_c) {
        return MARINE_PT_REASON_RANGE;
    }
    if (in->oil_press_kpa < cfg->min_oil_kpa ||
        in->oil_press_kpa > cfg->max_oil_kpa) {
        return MARINE_PT_REASON_RANGE;
    }
    if (!(in->link_up == 0.0 || in->link_up == 1.0)) {
        return MARINE_PT_REASON_RANGE;
    }
    if (!(in->dt_s > 0.0) || in->dt_s > cfg->max_dt_s) {
        return MARINE_PT_REASON_RANGE;
    }
    return MARINE_PT_REASON_OK;
}

static void ring_write(marine_pt_state_t *st, const marine_pt_record_t *rec) {
    uint32_t idx;
    if (st->ring_count < st->ring_cap) {
        idx = (st->ring_head + st->ring_count) % st->ring_cap;
        st->ring_count++;
    } else {
        idx = st->ring_head;
        st->ring_head = (st->ring_head + 1u) % st->ring_cap;
        st->dropped++;
    }
    st->ring[idx] = *rec;
}

marine_pt_decision_t marine_pt_evaluate(const marine_pt_config_t *cfg,
                                        const marine_pt_state_t *state,
                                        const marine_pt_input_t *input) {
    if (!cfg || !marine_pt_config_valid(cfg)) {
        return fail_closed(cfg, state, MARINE_PT_REASON_CONFIG);
    }
    if (!state || !input) {
        return fail_closed(cfg, state, MARINE_PT_REASON_ARG);
    }
    if (!marine_pt_state_valid(cfg, state)) {
        return fail_closed(cfg, state, MARINE_PT_REASON_ARG);
    }
    marine_pt_reason_t reason = validate_input(cfg, input);
    if (reason != MARINE_PT_REASON_OK) {
        return fail_closed(cfg, state, reason);
    }

    marine_pt_state_t next = *state;
    if (next.ring_cap == 0u) next.ring_cap = cfg->ring_capacity;

    next.rpm_state = high_direction_level(
        input->engine_rpm, cfg->rpm_warn, cfg->rpm_crit, cfg->rpm_hyst,
        state->rpm_state);
    next.torque_state = high_direction_level(
        input->torque_pct, cfg->torque_warn, cfg->torque_crit,
        cfg->torque_hyst, state->torque_state);
    next.coolant_state = high_direction_level(
        input->coolant_temp_c, cfg->coolant_warn, cfg->coolant_crit,
        cfg->coolant_hyst, state->coolant_state);
    next.oil_state = low_direction_level(
        input->oil_press_kpa, cfg->oil_warn_kpa, cfg->oil_crit_kpa,
        cfg->oil_hyst_kpa, state->oil_state);

    marine_pt_param_t worst_param =
        worst_of(next.rpm_state, next.torque_state, next.coolant_state,
                 next.oil_state);
    marine_pt_param_state_t worst_state =
        worst_state_of(next.rpm_state, next.torque_state, next.coolant_state,
                       next.oil_state);

    next.now_s = state->now_s + input->dt_s;
    bool link_up = input->link_up == 1.0;

    if (!link_up) {
        marine_pt_record_t rec;
        memset(&rec, 0, sizeof(rec));
        next.record_seq++;
        rec.seq = next.record_seq;
        rec.ts_s = next.now_s;
        rec.rpm = input->engine_rpm;
        rec.torque_pct = input->torque_pct;
        rec.coolant_temp_c = input->coolant_temp_c;
        rec.oil_press_kpa = input->oil_press_kpa;
        rec.alarm = (uint8_t)worst_state;
        rec.worst_param = (uint8_t)worst_param;
        ring_write(&next, &rec);
    }

    /* Event order: link edge first, then alarm change. Link events carry
     * the pending backlog in value; alarm events carry engine rpm. */
    if (link_up != state->last_link_up) {
        event_append(&next,
                     link_up ? MARINE_PT_EVENT_LINK_UP
                             : MARINE_PT_EVENT_LINK_DOWN,
                     (uint8_t)worst_state, (uint8_t)worst_param,
                     (double)next.ring_count);
    }
    if ((uint8_t)worst_state != (uint8_t)state->last_alarm) {
        event_append(&next, MARINE_PT_EVENT_ALARM_CHANGE,
                     (uint8_t)worst_state, (uint8_t)worst_param,
                     input->engine_rpm);
    }
    next.last_link_up = link_up;
    next.last_alarm = (marine_pt_alarm_t)worst_state;
    next.last_invalid = false;

    marine_pt_decision_t d;
    memset(&d, 0, sizeof(d));
    d.alarm_level = (marine_pt_alarm_t)worst_state;
    d.rpm_state = next.rpm_state;
    d.torque_state = next.torque_state;
    d.coolant_state = next.coolant_state;
    d.oil_state = next.oil_state;
    d.worst_param = worst_param;
    d.backlog = next.ring_count;
    d.dropped = next.dropped;
    d.event_count = next.event_count;
    d.valid = true;
    d.reason = MARINE_PT_REASON_OK;
    d.next_state = next;
    return d;
}
