void sample_ok(const unsigned char *b, unsigned n) {
    dlt698_data_t res;
    dlt698_data_t pool[64] = {0};
    unsigned short off = 0;
    if (dlt698_decode_data(b, n, &off, &res, pool, 64) != 0) return;
}
