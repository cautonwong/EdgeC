/**
 * @file iems_fire_safety_interlock.c
 * @brief Production Commercial Energy Storage Fire Suppression & Gas Interlock Implementation
 */

#include "iems_fire_safety_interlock.h"

#include <errno.h>
#include <math.h>
#include <string.h>

void iems_fire_interlock_init(iems_fire_safety_interlock_t* fire) {
    if (!fire) return;
    memset(fire, 0, sizeof(iems_fire_safety_interlock_t));
    fire->current_stage = FIRE_STAGE_NORMAL;
    fire->release_countdown_s = 30.0;  // evaluate 本地扩展的初始倒计时
}

int iems_fire_interlock_evaluate(iems_fire_safety_interlock_t* fire, double co, double h2,
                                 double temp, bool smoke, bool water, double dt_s) {
    if (!fire) return -1;

    fire->co_ppm = co;
    fire->h2_ppm = h2;
    fire->cabin_temp_c = temp;
    fire->is_smoke_detected = smoke;
    fire->is_water_immersion = water;

    const bool latched_estop = fire->is_pcs_emergency_stop;
    const bool latched_breaker = fire->is_hv_breaker_tripped;
    const bool latched_gas = fire->is_gas_released;

    /* Non-finite sensor data is not "safe": fail safe at alarm stage 2 and
     * never let a NaN/Inf reading downgrade a latched release. */
    if (!isfinite(co) || !isfinite(h2) || !isfinite(temp) || !isfinite(dt_s)) {
        if (fire->current_stage != FIRE_STAGE_3_RELEASE) {
            fire->current_stage = FIRE_STAGE_2_ALARM;
        }
        fire->is_sound_light_alarm = true;
        fire->is_pcs_emergency_stop = true;
        fire->is_fire_damper_closed = true;
        fire->is_ventilation_fan_on = false;
        fire->is_hv_breaker_tripped = latched_breaker;
        fire->is_gas_released = latched_gas;
        if (!latched_gas) fire->release_countdown_s = 30.0;
        return 0;
    }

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
        fire->is_fire_damper_closed = true;
        fire->is_ventilation_fan_on = false;
        fire->release_countdown_s = 30.0;
    }
    // Stage 1 Check: Early Warning (Trace Gas Detection)
    else if (co > 30.0 || h2 > 100.0 || temp > 45.0) {
        fire->current_stage = FIRE_STAGE_1_WARNING;
        fire->is_sound_light_alarm = true;
        fire->is_ventilation_fan_on = true;  // Turn on fan to dilute combustible gas
        fire->is_fire_damper_closed = false;
        fire->release_countdown_s = 30.0;
    }
    // Normal Stage
    else {
        fire->current_stage = FIRE_STAGE_NORMAL;
        fire->is_sound_light_alarm = false;
        fire->is_ventilation_fan_on = false;
        fire->is_fire_damper_closed = false;
        fire->release_countdown_s = 30.0;
    }

    /* Once tripped, the shutdown outputs and gas release stay latched until an
     * explicit reset from a safe reading. */
    if (latched_gas) {
        fire->current_stage = FIRE_STAGE_3_RELEASE;
        fire->is_sound_light_alarm = true;
        fire->is_fire_damper_closed = true;
        fire->is_ventilation_fan_on = false;
    }
    /* A latched emergency stop keeps at least a Stage 2 alarm (sound/light on,
     * damper closed, fan off) even when every sensor later reads zero. Without
     * this, a burned-out sensor would reopen the damper while the PCS is still
     * locked out. */
    if (latched_estop && fire->current_stage < FIRE_STAGE_2_ALARM) {
        fire->current_stage = FIRE_STAGE_2_ALARM;
    }
    if (latched_estop) {
        fire->is_sound_light_alarm = true;
        fire->is_fire_damper_closed = true;
        fire->is_ventilation_fan_on = false;
    }
    fire->is_pcs_emergency_stop = fire->is_pcs_emergency_stop || latched_estop;
    fire->is_hv_breaker_tripped = fire->is_hv_breaker_tripped || latched_breaker;
    fire->is_gas_released = fire->is_gas_released || latched_gas;

    return 0;
}

int iems_fire_interlock_reset(iems_fire_safety_interlock_t* fire) {
    if (!fire) return -1;

    /* A tick trip stays latched while any valid sensor still reports danger or
     * while the sensor set is incomplete: clearing it then would fail open. */
    const bool tick_trip_active =
        (fire->last_valid_mask & fire->last_active_mask & IEMS_FIRE_INPUT_MASK_ALL) != 0u;
    const bool tick_sensors_offline =
        fire->last_tick_ms != 0u &&
        (fire->last_valid_mask & IEMS_FIRE_INPUT_MASK_ALL) != IEMS_FIRE_INPUT_MASK_ALL;
    if (tick_trip_active || tick_sensors_offline) {
        return -EBUSY;
    }

    const bool safe = isfinite(fire->co_ppm) && isfinite(fire->h2_ppm) &&
                      isfinite(fire->cabin_temp_c) && fire->co_ppm <= 30.0 &&
                      fire->h2_ppm <= 100.0 && fire->cabin_temp_c <= 45.0 &&
                      !fire->is_smoke_detected && !fire->is_water_immersion;
    if (!safe) {
        return -EBUSY;
    }

    fire->current_stage = FIRE_STAGE_NORMAL;
    fire->is_sound_light_alarm = false;
    fire->is_ventilation_fan_on = false;
    fire->is_fire_damper_closed = false;
    fire->is_pcs_emergency_stop = false;
    fire->is_hv_breaker_tripped = false;
    fire->is_gas_released = false;
    fire->release_countdown_s = 30.0;
    return 0;
}

int iems_fire_interlock_tick(iems_fire_safety_interlock_t* fire, const iems_fire_inputs_t* inputs,
                             uint64_t now_ms) {
    if (!fire || !inputs || now_ms == 0u) return -1;

    if (fire->last_tick_ms != 0u && now_ms <= fire->last_tick_ms) {
        fire->clock_regressions++;
        return 0;
    }

    fire->last_tick_ms = now_ms;
    fire->tick_count++;
    fire->last_valid_mask = inputs->valid_mask;
    fire->last_active_mask = inputs->active_mask;

    const uint32_t valid = inputs->valid_mask & IEMS_FIRE_INPUT_MASK_ALL;
    if (valid != IEMS_FIRE_INPUT_MASK_ALL) {
        fire->unavailable_ticks++;
        if (fire->unavailable_ticks > IEMS_FIRE_UNAVAILABLE_MAX_TICKS) {
            fire->is_pcs_emergency_stop = true;
        }
    } else {
        fire->unavailable_ticks = 0;
    }

    const uint32_t danger = valid & inputs->active_mask & IEMS_FIRE_INPUT_MASK_ALL;
    if (danger != 0u) {
        fire->is_pcs_emergency_stop = true;
    } else if (valid == IEMS_FIRE_INPUT_MASK_ALL &&
               fire->current_stage < FIRE_STAGE_2_ALARM && !fire->is_gas_released) {
        /* Only a confirmed all-valid, all-clear sample without a latched
         * stage-2/release condition clears the trip. */
        fire->is_pcs_emergency_stop = false;
    }
    /* Otherwise sensor loss or a latched alarm/release keeps the trip set. */
    return 0;
}
