int iems_exec_translate_write(const char *proto, uint32_t tag_id, double value) {
    (void)proto; (void)tag_id;
    if (!isfinite(value)) return -1;
    return 0;
}
