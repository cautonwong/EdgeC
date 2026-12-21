static int _dcu_storage_flush_locked(dcu_storage_t* s) {
  if (sqlite3_exec(s->db, "BEGIN;", NULL, NULL, NULL) != SQLITE_OK) return -1;
  storage->cache_count = 0;
  return 0;
}
int dcu_storage_trim_freeze(dcu_storage_t* s) {
  sqlite3_stmt* stmt = s->stmt_trim_freeze;
  return stmt ? 0 : -2;
}
