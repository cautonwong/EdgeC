/**
 * @file iems_alarm_evaluator.c
 * @brief Pure rule evaluation wired to the alarm state machine.
 */

#include "iems_alarm_evaluator.h"

#include <math.h>
#include <string.h>

#include "edge_log.h"

static bool _condition_holds(uint8_t op, double value, double threshold) {
    switch (op) {
        case IEMS_ALARM_OP_GT:
            return value > threshold;
        case IEMS_ALARM_OP_GE:
            return value >= threshold;
        case IEMS_ALARM_OP_LT:
            return value < threshold;
        case IEMS_ALARM_OP_LE:
            return value <= threshold;
        default:
            return false; /* unknown operator never fires */
    }
}

int iems_alarm_evaluator_init(iems_alarm_evaluator_t *ev, const iems_alarm_registry_t *reg,
                              const iems_alarm_rule_t *rules, size_t count, size_t *wired) {
    if (wired) *wired = 0;
    if (!ev) return -1;
    memset(ev, 0, sizeof(*ev));
    if (count > IEMS_ALARM_RULE_MAX) return -1;
    if (count > 0 && !rules) return -1;
    if (!reg) return -1; /* no definitions = never fabricate an alarm */

    for (size_t i = 0; i < count; i++) {
        const iems_alarm_rule_t *rule = &rules[i];
        if (rule->tag_id == IEMS_POINT_TAG_NONE || !isfinite(rule->threshold)) continue;
        if (!iems_alarm_registry_find_by_code(reg, rule->code, rule->reason_code)) continue;
        ev->rules[ev->rule_count] = *rule;
        ev->rules[ev->rule_count].observed = false;
        ev->rules[ev->rule_count].last_holds = false;
        ev->rule_count++;
    }
    if (wired) *wired = ev->rule_count;
    return 0;
}

void iems_alarm_evaluator_set_observer(iems_alarm_evaluator_t *ev,
                                       const iems_alarm_evaluator_observer_t *observer) {
    if (!ev) return;
    if (observer) {
        ev->observer = *observer;
    } else {
        memset(&ev->observer, 0, sizeof(ev->observer));
    }
}

int iems_alarm_evaluator_step(iems_alarm_evaluator_t *ev,
                              const edge_latest_value_port_t *values, uint64_t now_ms) {
    if (!ev || !values || !values->read) return -1;

    int transitions = 0;
    for (uint32_t i = 0; i < ev->rule_count; i++) {
        iems_alarm_rule_t *rule = &ev->rules[i];
        PipeMsg msg = {0};
        if (values->read(values->ctx, rule->tag_id, &msg) != 0) continue;
        double value = msg.payload.val.f;
        bool holds = _condition_holds(rule->op, value, rule->threshold);

        if (!rule->observed) {
            rule->observed = true;
            if (holds && ev->observer.raised) {
                ev->observer.raised(ev->observer.ctx, rule->tag_id, rule->code, rule->reason_code,
                                    now_ms, true);
            } else if (!holds && ev->observer.recovered) {
                ev->observer.recovered(ev->observer.ctx, rule->tag_id, rule->code,
                                       rule->reason_code, now_ms);
            }
        } else if (holds && !rule->last_holds && ev->observer.raised) {
            ev->observer.raised(ev->observer.ctx, rule->tag_id, rule->code, rule->reason_code,
                                now_ms, false);
        } else if (!holds && rule->last_holds && ev->observer.recovered) {
            ev->observer.recovered(ev->observer.ctx, rule->tag_id, rule->code, rule->reason_code,
                                   now_ms);
        }
        rule->last_holds = holds;

        if (holds) {
            if (iems_alarm_state_raise(&ev->state, rule->tag_id, rule->code,
                                       rule->reason_code) == 0) {
                transitions++;
                LOG_INFO(LOG_CAT_CORE,
                         "IEMS alarm raise: alarmCode %u reason=%d tag=%u value=%.6g threshold=%g",
                         rule->code, rule->reason_code, rule->tag_id, value, rule->threshold);
            }
        } else if (iems_alarm_state_recover(&ev->state, rule->tag_id, rule->code,
                                            rule->reason_code, now_ms) == 0) {
            transitions++;
            LOG_INFO(LOG_CAT_CORE,
                     "IEMS alarm recover: alarmCode %u reason=%d tag=%u value=%.6g threshold=%g",
                     rule->code, rule->reason_code, rule->tag_id, value, rule->threshold);
        }
    }
    return transitions;
}
