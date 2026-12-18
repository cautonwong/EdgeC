int iems_fire_interlock_tick(iems_fire_safety_interlock_t *fire, const iems_fire_inputs_t *inputs) {
    uint32_t valid = inputs->valid_mask;
    if (valid != ALL) {
        fire->unavailable_ticks++;
        if (fire->unavailable_ticks > IEMS_FIRE_UNAVAILABLE_MAX_TICKS) {
            fire->is_pcs_emergency_stop = true;
        }
    } else {
        fire->unavailable_ticks = 0;
    }
    if (valid == ALL && fire->current_stage < FIRE_STAGE_2_ALARM &&
        !fire->is_gas_released) {
        fire->is_pcs_emergency_stop = false;
    }
    return 0;
}
