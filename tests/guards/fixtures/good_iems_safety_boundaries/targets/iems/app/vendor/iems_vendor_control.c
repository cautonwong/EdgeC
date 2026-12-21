void iems_vendor_control_stop(iems_vendor_control_t *vc) {
    vc->polling = false;
    uv_timer_stop(vc->timer);
}
