/**
 * @file dcu_soe_event_engine.c
 * @brief Production SGCC/CSG DL/T 698.45 3xxx Event Alarms & SOE Engine Implementation
 */

#include "dcu_soe_event_engine.h"

#include <stdio.h>
#include <string.h>

void dcu_soe_init(dcu_soe_event_engine_t* engine) {
    if (!engine) return;
    memset(engine, 0, sizeof(dcu_soe_event_engine_t));
}

int dcu_soe_record_event(dcu_soe_event_engine_t* engine, uint16_t oad_code, const char* addr,
                         uint32_t dev_id, dcu_event_state_t state, double val,
                         uint64_t timestamp_ms, const char* desc) {
    if (!engine) return -1;

    uint32_t idx = engine->head % DCU_MAX_SOE_EVENTS;
    dcu_soe_event_record_t* rec = &engine->records[idx];

    rec->event_id = ++engine->total_events_logged;
    rec->oad_event_code = oad_code;
    if (addr) {
        strncpy(rec->meter_addr, addr, sizeof(rec->meter_addr) - 1);
    } else {
        rec->meter_addr[0] = '\0';
    }
    rec->device_id = dev_id;
    rec->state = state;
    rec->soe_timestamp_ms = timestamp_ms;
    if (state == EVT_STATE_TRIGGERED) {
        rec->trigger_value = val;
        rec->restore_value = 0.0;
        engine->active_alarm_count++;
    } else {
        rec->restore_value = val;
        if (engine->active_alarm_count > 0) {
            engine->active_alarm_count--;
        }
    }
    if (desc) {
        strncpy(rec->description, desc, sizeof(rec->description) - 1);
    } else {
        rec->description[0] = '\0';
    }

    engine->head = (engine->head + 1) % DCU_MAX_SOE_EVENTS;
    return 0;
}

uint32_t dcu_soe_get_active_alarms(const dcu_soe_event_engine_t* engine) {
    if (!engine) return 0;
    return engine->active_alarm_count;
}

static int _app_alarm_find(dcu_soe_event_engine_t *engine, const char *source, const char *code) {
    for (int i = 0; i < DCU_MAX_APP_ALARMS; i++) {
        dcu_app_alarm_t *slot = &engine->app_alarms[i];
        if (slot->active && strcmp(slot->source, source) == 0 && strcmp(slot->code, code) == 0) {
            return i;
        }
    }
    return -1;
}

int dcu_soe_raise_app_alarm(dcu_soe_event_engine_t *engine, const char *source, const char *code,
                            const char *severity, const char *detail, uint64_t timestamp_ms) {
    if (!engine || !source || !source[0] || !code || !code[0] || !severity || !severity[0]) {
        return DCU_APP_ALARM_ERR_INVALID;
    }
    if (strlen(source) >= sizeof(engine->app_alarms[0].source) ||
        strlen(code) >= sizeof(engine->app_alarms[0].code) ||
        strlen(severity) >= sizeof(engine->app_alarms[0].level) ||
        (detail && strlen(detail) >= sizeof(engine->app_alarms[0].detail))) {
        return DCU_APP_ALARM_ERR_INVALID;
    }
    int idx = _app_alarm_find(engine, source, code);
    if (idx < 0) {
        int source_active = 0;
        int free_idx = -1;
        for (int i = 0; i < DCU_MAX_APP_ALARMS; i++) {
            if (!engine->app_alarms[i].active) {
                if (free_idx < 0) free_idx = i;
                continue;
            }
            if (strcmp(engine->app_alarms[i].source, source) == 0) source_active++;
        }
        if (source_active >= DCU_MAX_APP_ALARMS_PER_SOURCE || free_idx < 0) {
            return DCU_APP_ALARM_ERR_QUOTA;
        }
        idx = free_idx;
        memset(&engine->app_alarms[idx], 0, sizeof(engine->app_alarms[idx]));
        engine->app_alarms[idx].active = 1;
        snprintf(engine->app_alarms[idx].source, sizeof(engine->app_alarms[idx].source), "%s",
                 source);
        snprintf(engine->app_alarms[idx].code, sizeof(engine->app_alarms[idx].code), "%s", code);
        if (engine->active_alarm_count < UINT32_MAX) engine->active_alarm_count++;
    }
    snprintf(engine->app_alarms[idx].level, sizeof(engine->app_alarms[idx].level), "%s", severity);
    snprintf(engine->app_alarms[idx].detail, sizeof(engine->app_alarms[idx].detail), "%s",
             detail ? detail : "");
    engine->app_alarms[idx].raised_ms = timestamp_ms;
    return 0;
}

int dcu_soe_clear_app_alarm(dcu_soe_event_engine_t *engine, const char *source, const char *code,
                            uint64_t timestamp_ms) {
    (void)timestamp_ms;
    if (!engine || !source || !code) return -1;
    int idx = _app_alarm_find(engine, source, code);
    if (idx < 0) return 0;
    engine->app_alarms[idx].active = 0;
    engine->app_alarms[idx].raised_ms = timestamp_ms;
    if (engine->active_alarm_count > 0) engine->active_alarm_count--;
    return 0;
}

int dcu_soe_clear_app_source(dcu_soe_event_engine_t *engine, const char *source) {
    if (!engine || !source || !source[0]) return -1;
    for (int i = 0; i < DCU_MAX_APP_ALARMS; i++) {
        dcu_app_alarm_t *slot = &engine->app_alarms[i];
        if (!slot->active || strcmp(slot->source, source) != 0) continue;
        slot->active = 0;
        if (engine->active_alarm_count > 0) engine->active_alarm_count--;
    }
    return 0;
}

int dcu_soe_app_alarm_active(const dcu_soe_event_engine_t *engine, const char *source,
                             const char *code) {
    if (!engine || !source || !code) return 0;
    for (int i = 0; i < DCU_MAX_APP_ALARMS; i++) {
        const dcu_app_alarm_t *slot = &engine->app_alarms[i];
        if (slot->active && strcmp(slot->source, source) == 0 && strcmp(slot->code, code) == 0) {
            return 1;
        }
    }
    return 0;
}
