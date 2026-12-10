void sample_bad(const unsigned char *b, unsigned n) {
    dlt698_data_t res;
    unsigned short off = 0;
    if (dlt698_decode_data(b, n, &off, &res, (dlt698_data_t[64]){0}, 64) != 0) return;
}
