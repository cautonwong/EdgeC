/**
 * @file iems_fire_safety_interlock.c
 * @brief Production Commercial Energy Storage Fire Suppression & Gas Interlock Implementation
 */

#include "iems_fire_safety_interlock.h"

#include <string.h>

void iems_fire_interlock_init(iems_fire_safety_interlock_t* fire) {
    if (!fire) return;
    memset(fire, 0, sizeof(iems_fire_safety_interlock_t));
    fire->current_stage = FIRE_STAGE_NORMAL;
    fire->release_countdown_ms = IEMS_FIRE_RELEASE_DELAY_MS;
    fire->release_countdown_s = 30.0;  // 30s 撤离倒计时
}

int iems_fire_interlock_evaluate(iems_fire_safety_interlock_t* fire, double co, double h2,
                                 double temp, bool smoke, bool water, double dt_s) {
    if (!fire) return -1;

    fire->co_ppm = co;
    fire->h2_ppm = h2;
    fire->cabin_temp_c = temp;
    fire->is_smoke_detected = smoke;
    fire->is_water_immersion = water;

    // Stage 3 Check: Dual Confirmation (Gas + Smoke or Extreme Temperature)
    if ((co > 100.0 && smoke) || (h2 > 800.0 && smoke) || temp > 70.0) {
        fire->current_stage = FIRE_STAGE_3_RELEASE;
        fire->is_sound_light_alarm = true;
        fire->is_pcs_emergency_stop = true;
        fire->is_hv_breaker_tripped = true;
        fire->is_fire_damper_closed = true;
        fire->is_ventilation_fan_on = false;  // Stop fan to prevent oxygen supply

        double step = (dt_s > 0.0) ? dt_s : 0.1;
        if (fire->release_countdown_s > step) {
            fire->release_countdown_s -= step;
        } else {
            fire->release_countdown_s = 0.0;
            fire->is_gas_released = true;
        }
    }
    // Stage 2 Check: Single Strong Confirmation (Smoke or Heavy Gas)
    else if (smoke || co > 50.0 || h2 > 500.0 || temp > 55.0 || water) {
        fire->current_stage = FIRE_STAGE_2_ALARM;
        fire->is_sound_light_alarm = true;
        fire->is_pcs_emergency_stop = true;
        fire->is_hv_breaker_tripped = false;
        fire->is_fire_damper_closed = true;
        fire->is_ventilation_fan_on = false;
        fire->is_gas_released = false;
        fire->release_countdown_s = 30.0;
    }
    // Stage 1 Check: Early Warning (Trace Gas Detection)
    else if (co > 30.0 || h2 > 100.0 || temp > 45.0) {
        fire->current_stage = FIRE_STAGE_1_WARNING;
        fire->is_sound_light_alarm = true;
        fire->is_ventilation_fan_on = true;  // Turn on fan to dilute combustible gas
        fire->is_fire_damper_closed = false;
        fire->is_pcs_emergency_stop = false;
        fire->is_hv_breaker_tripped = false;
        fire->is_gas_released = false;
        fire->release_countdown_s = 30.0;
    }
    // Normal Stage
    else {
        fire->current_stage = FIRE_STAGE_NORMAL;
        fire->is_sound_light_alarm = false;
        fire->is_ventilation_fan_on = false;
        fire->is_fire_damper_closed = false;
        fire->is_pcs_emergency_stop = false;
        fire->is_hv_breaker_tripped = false;
        fire->is_gas_released = false;
        fire->release_countdown_s = 30.0;
    }

    return 0;
}

int iems_fire_interlock_tick(iems_fire_safety_interlock_t* fire, const iems_fire_inputs_t* inputs,
                             uint64_t now_ms) {
    if (!fire || !inputs || now_ms == 0u) return -1;

    if (fire->last_tick_ms != 0u && now_ms <= fire->last_tick_ms) {
        fire->clock_regressions++;
        return 0;
    }

    const uint64_t prev_tick_ms = fire->last_tick_ms;
    fire->last_tick_ms = now_ms;
    fire->tick_count++;
    fire->last_valid_mask = inputs->valid_mask;
    fire->last_active_mask = inputs->active_mask;

    if ((inputs->valid_mask & IEMS_FIRE_INPUT_MASK_ALL) != IEMS_FIRE_INPUT_MASK_ALL) {
        fire->unavailable_ticks++;
    }

    if ((inputs->valid_mask & inputs->active_mask) != 0u) {
        if (fire->current_stage != FIRE_STAGE_3_RELEASE) {
            /* 进入拍只置输出与满倒计时，不递减。 */
            fire->current_stage = FIRE_STAGE_3_RELEASE;
            fire->is_sound_light_alarm = true;
            fire->is_pcs_emergency_stop = true;
            fire->is_hv_breaker_tripped = true;
            fire->is_fire_damper_closed = true;
            fire->is_ventilation_fan_on = false;
            fire->is_gas_released = false;
            fire->release_countdown_ms = IEMS_FIRE_RELEASE_DELAY_MS;
        } else if (prev_tick_ms != 0u) {
            uint64_t dt_ms = now_ms - prev_tick_ms;
            if (dt_ms > 1000u) {
                fire->dt_clamped++;
                dt_ms = 1000u;
            }
            if (fire->release_countdown_ms > dt_ms) {
                fire->release_countdown_ms -= (uint32_t)dt_ms;
            } else if (!fire->is_gas_released) {
                fire->release_countdown_ms = 0u;
                fire->is_gas_released = true;
                fire->releases++;
            }
        }
    } else {
        fire->current_stage = FIRE_STAGE_NORMAL;
        fire->is_sound_light_alarm = false;
        fire->is_ventilation_fan_on = false;
        fire->is_fire_damper_closed = false;
        fire->is_pcs_emergency_stop = false;
        fire->is_hv_breaker_tripped = false;
        fire->is_gas_released = false;
        fire->release_countdown_ms = IEMS_FIRE_RELEASE_DELAY_MS;
    }

    fire->release_countdown_s = (double)fire->release_countdown_ms / 1000.0;
    return 0;
}
