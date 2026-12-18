bool iems_control_loop_gate_open(const iems_node_t *node, bool site) {
    (void)site;
    return fire->unavailable_ticks > IEMS_FIRE_UNAVAILABLE_MAX_TICKS;
}
iems_bess_t *iems_control_loop_bess_create(iems_control_loop_ctx_t *ctx, iems_bess_storage_t *s,
                                           const iems_site_config_t *site) {
    uint8_t count = site->bess_cabinet_count;
    if (count > 1) { return NULL; }
    return bess;
}
