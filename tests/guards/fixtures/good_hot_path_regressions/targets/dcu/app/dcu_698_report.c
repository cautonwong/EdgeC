static int _next_db(void) {
  _encode_batch(items, n, piid, body, cap, len);
  _encode_batch(items, 1, piid, body, cap, len);
  _encode_batch(&item, 1, piid, body, cap, len);
}
