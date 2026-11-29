static void _iems_node_publish_pcs_control(void *node) {
    pipe_msg_init_scalar(node, IEMS_TAG_PCS_CONTROL, 0.0, 0);
}

int iems_node_apply_pcs_command(void *node) {
    return node->execution.write_tag(0, 1, 2, IEMS_TAG_PCS_CONTROL, 1.0, "x", 0, 0);
}

int iems_node_write_tag(void *node, uint32_t tag_id) {
    return node->execution.write_tag(0, 1, 2, tag_id, 1.0, "x", 0, 0);
}
