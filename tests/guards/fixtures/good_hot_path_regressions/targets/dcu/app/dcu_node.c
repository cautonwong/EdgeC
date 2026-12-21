void dcu_node_destroy(dcu_node_t *node) {
  dcu_698_report_unbind_db(node->storage.db);
  dcu_storage_destroy(&node->storage);
}
