void rogue_pcs_write(struct iems_node_s *node) {
    node->execution.write_tag(0, 1, 2, 8005, 1.0, "ModbusRTU", 0, 0);
}

void rogue_pcs_publish(void *msg) {
    pipe_msg_init_scalar(msg, IEMS_TAG_PCS_CONTROL, 1.0, 0);
}
