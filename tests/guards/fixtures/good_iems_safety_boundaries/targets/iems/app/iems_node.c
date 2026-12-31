int iems_node_write_tag(iems_node_t *node, double value, uint32_t tag_id) {
    if (node->execution.shadow_mode) return -100;
    if (!isfinite(value)) return -106;
    if (!atomic_load(&node->write_enable)) return -102;
    if (node->wd_stats.watchdog_degraded) return -108;
    if (node->fire_safety.is_pcs_emergency_stop || node->fire_safety.is_hv_breaker_tripped ||
        node->fire_safety.current_stage >= FIRE_STAGE_2_ALARM) return -109;
    return node->execution.write_tag(node->execution.ctx, 0, 1, tag_id, value, "p", 0, 0);
}
static void _iems_pcs_write_done(void *user, int status) {
    iems_node_t *node = (iems_node_t *)user;
    double kw = 0.0;
    if (status == 0) atomic_store(&node->verified_kw, kw);
}
int iems_node_apply_pcs_command(iems_node_t *node, const iems_pcs_command_t *cmd) {
    (void)node; (void)cmd;
    return 0;
}
int iems_node_emergency_trip(iems_node_t *node, const char *reason) {
    (void)reason;
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    (void)iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_FAULT);
    return 0;
}
int iems_node_stop(iems_node_t *node) {
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    (void)iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_STANDBY);
    return 0;
}
