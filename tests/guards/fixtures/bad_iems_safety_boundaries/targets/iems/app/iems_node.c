int iems_node_write_tag(iems_node_t *node, double value, uint32_t tag_id) {
    if (node->execution.shadow_mode) return -100;
    if (!node->write_enable) return -102;
    if (node->wd_stats.watchdog_degraded) return -108;
    if (node->fire_safety.is_pcs_emergency_stop || node->fire_safety.is_hv_breaker_tripped ||
        node->fire_safety.current_stage >= FIRE_STAGE_2_ALARM) return -109;
    return node->execution.write_tag(node->execution.ctx, 0, 1, tag_id, value, "p", 0, 0);
}
