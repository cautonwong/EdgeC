int iems_pcs_dispatcher_dispatch(iems_multi_pcs_dispatcher_t *disp, double total_demand_kw,
                                 double dt_s) {
    if (!isfinite(total_demand_kw) || !isfinite(dt_s)) return -1;
    if (total_effective_capacity <= 0.001) {
        disp->last_total_dispatched_kw = 0.0;
        return -2;
    }
    if (target_ramp_kw > total_effective_capacity) target_ramp_kw = total_effective_capacity;
    if (target_ramp_kw < -total_effective_capacity) target_ramp_kw = -total_effective_capacity;
    return 0;
}
