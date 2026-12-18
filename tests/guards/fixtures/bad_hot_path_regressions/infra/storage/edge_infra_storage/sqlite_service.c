static void _gc_worker(uv_work_t *req) {}
static int _gc_start_async(sqlite_svc_t *svc) {
  return uv_queue_work(svc->loop, &svc->gc_work_req, _gc_worker, _gc_after);
}
static void _on_storage_gc(uv_timer_t *h) { (void)_gc_start_async(h->data); }
int sqlite_svc_flush_sync(sqlite_svc_t *svc) {
  return _flush_batch_internal(svc, svc->db, svc->active_buf);
}
void sqlite_svc_destroy(sqlite_svc_t *svc) {
  if (svc->flush_buf->count > 0) {}
}
