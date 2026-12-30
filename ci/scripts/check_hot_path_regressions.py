#!/usr/bin/env python3
"""check_hot_path_regressions.py - regressions for the 7x24 storage/event hot paths.

Each rule pins one observable hot-path invariant from the storage/DCU review:
- Modbus RTU decode has no per-frame stderr dump/flush.
- sqlite_service flush_sync never mutates flush_buf, destroy flushes it, and
  the GC timer offloads through uv_queue_work instead of running on the loop.
- dcu_storage flush checks SQL step results and rolls back without dropping
  the cache; trim reuses its precompiled statement.
- dcu_698_report drops/falls back on unencodable entries instead of hanging.
- dcu_event_monitor keeps per-phase state including C tags.
- dcu_node_destroy unbinds the report queue before closing storage.
"""

import argparse
import os
import re
import sys

PREFIX = "[HOT_PATH_REGRESSION]"
FILES = {
    "modbus": "components/modbus_codec/src/modbus_codec.c",
    "event": "targets/dcu/app/dcu_event_monitor.c",
    "report": "targets/dcu/app/dcu_698_report.c",
    "node": "targets/dcu/app/dcu_node.c",
    "sqlite": "infra/storage/edge_infra_storage/sqlite_service.c",
    "storage": "targets/dcu/app/dcu_storage.c",
}


def extract_function(text, name):
    match = re.search(rf"\b{re.escape(name)}\s*\([^;{{}}]*\)\s*\{{", text, re.DOTALL)
    if not match:
        return None
    start = match.end() - 1
    depth = 0
    for i in range(start, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start : i + 1]
    return None


def check_files(files):
    violations = []

    def add(rel, code, message):
        violations.append((rel, code, message))

    modbus = files.get(FILES["modbus"])
    if modbus is not None:
        if "[MODBUS_DECODE]" in modbus or 'fprintf(stderr, "%02X "' in modbus:
            add(FILES["modbus"], "MODBUS_PER_FRAME_STDERR",
                "Modbus decode must not dump/flush stderr per frame")

    event = files.get(FILES["event"])
    if event is not None:
        missing = [tag for tag in ("TAG_VOLTAGE_C", "TAG_CURRENT_C") if tag not in event]
        if missing or "[MAX_METERS][MONITOR_PHASE_COUNT]" not in event:
            add(FILES["event"], "EVENT_MONITOR_PHASE_STATE",
                "event monitor must keep [slot][phase] state and wire C-phase tags "
                f"(missing: {', '.join(missing) or 'per-phase array'})")

    report = files.get(FILES["report"])
    if report is not None:
        if "if (*len == 0) return 0;" in report:
            add(FILES["report"], "REPORT_EMPTY_BATCH_NO_DEQUEUE",
                "empty/failed encode must not return without dropping the head entry")
        if "_encode_batch(items, n" in report and (
                "_encode_batch(items, 1" not in report
                or "_encode_batch(&item, 1" not in report):
            add(FILES["report"], "REPORT_SINGLE_FALLBACK_MISSING",
                "batch encode failure must fall back to single-item encoding")

    node = files.get(FILES["node"])
    if node is not None:
        body = extract_function(node, "dcu_node_destroy")
        if not body:
            add(FILES["node"], "NODE_DESTROY_MISSING",
                "dcu_node_destroy definition not found")
        else:
            unbind = body.find("dcu_698_report_unbind")
            destroy = body.find("dcu_storage_destroy")
            if unbind < 0 or destroy < 0 or unbind > destroy:
                add(FILES["node"], "NODE_DESTROY_DANGLING_REPORT_DB",
                    "dcu_node_destroy must unbind the report queue before closing storage")

    sqlite = files.get(FILES["sqlite"])
    if sqlite is not None:
        gc_timer = extract_function(sqlite, "_on_storage_gc")
        if not gc_timer or "sqlite_svc_gc_now" in gc_timer:
            add(FILES["sqlite"], "GC_SYNC_ON_TIMER",
                "GC timer must not call synchronous sqlite_svc_gc_now on the loop thread")
        gc_start = extract_function(sqlite, "_gc_start_async")
        if not gc_start or "uv_queue_work" not in gc_start or "_gc_worker" not in sqlite:
            add(FILES["sqlite"], "GC_NOT_OFFLOADED",
                "GC timer execution must be queued with uv_queue_work")
        flush_sync = extract_function(sqlite, "sqlite_svc_flush_sync")
        if not flush_sync or re.search(r"flush_buf\s*=", flush_sync):
            add(FILES["sqlite"], "FLUSH_SYNC_MUTATES_FLUSH_BUF",
                "sqlite_svc_flush_sync must not swap/mutate flush_buf")
        destroy = extract_function(sqlite, "sqlite_svc_destroy")
        if not destroy or "flush_buf" not in destroy:
            add(FILES["sqlite"], "DESTROY_SKIPS_RETRY_BUF",
                "sqlite_svc_destroy must flush a non-empty retry flush_buf")

    storage = files.get(FILES["storage"])
    if storage is not None:
        flush = extract_function(storage, "_dcu_storage_flush_locked")
        if (not flush or flush.count("cache_count = 0") != 1
                or "!= SQLITE_OK" not in flush):
            add(FILES["storage"], "FLUSH_IGNORES_SQL_ERRORS",
                "DCU storage flush must check SQL steps/commit and clear cache only on success")
        trim = extract_function(storage, "dcu_storage_trim_freeze")
        if trim and "sqlite3_prepare_v2" in trim:
            add(FILES["storage"], "TRIM_REPREPARES",
                "dcu_storage_trim_freeze must reuse the precompiled trim statement")

    return violations


def load_files(root):
    files = {}
    for rel in FILES.values():
        path = os.path.join(root, rel)
        if os.path.isfile(path):
            with open(path, encoding="utf-8", errors="replace") as handle:
                files[rel] = handle.read()
    return files


GOOD_FILES = {
    FILES["modbus"]: "int modbus_rtu_decode_frame_ex(void) { return 0; }\n",
    FILES["event"]: (
        "typedef struct { uint64_t start[MAX_METERS][MONITOR_PHASE_COUNT]; } ctx_t;\n"
        "int tags[] = {TAG_VOLTAGE_C, TAG_CURRENT_C};\n"
    ),
    FILES["report"]: (
        "static int _next_db(void) {\n"
        "  _encode_batch(items, n, piid, body, cap, len);\n"
        "  _encode_batch(items, 1, piid, body, cap, len);\n"
        "  _encode_batch(&item, 1, piid, body, cap, len);\n"
        "}\n"
    ),
    FILES["node"]: (
        "void dcu_node_destroy(dcu_node_t *node) {\n"
        "  dcu_698_report_unbind_db(node->storage.db);\n"
        "  dcu_storage_destroy(&node->storage);\n"
        "}\n"
    ),
    FILES["sqlite"]: (
        "static void _gc_worker(uv_work_t *req) {}\n"
        "static int _gc_start_async(sqlite_svc_t *svc) {\n"
        "  return uv_queue_work(svc->loop, &svc->gc_work_req, _gc_worker, _gc_after);\n"
        "}\n"
        "static void _on_storage_gc(uv_timer_t *h) { (void)_gc_start_async(h->data); }\n"
        "int sqlite_svc_flush_sync(sqlite_svc_t *svc) {\n"
        "  return _flush_batch_internal(svc, svc->db, svc->active_buf);\n"
        "}\n"
        "void sqlite_svc_destroy(sqlite_svc_t *svc) {\n"
        "  if (svc->flush_buf->count > 0) {}\n"
        "}\n"
    ),
    FILES["storage"]: (
        "static int _dcu_storage_flush_locked(dcu_storage_t* s) {\n"
        "  if (sqlite3_exec(s->db, \"BEGIN;\", NULL, NULL, NULL) != SQLITE_OK) return -1;\n"
        "  storage->cache_count = 0;\n"
        "  return 0;\n"
        "}\n"
        "int dcu_storage_trim_freeze(dcu_storage_t* s) {\n"
        "  sqlite3_stmt* stmt = s->stmt_trim_freeze;\n"
        "  return stmt ? 0 : -2;\n"
        "}\n"
    ),
}


def selftest():
    if check_files(GOOD_FILES):
        print("❌ [SELFTEST] good fixture rejected")
        return 1
    bad_cases = [
        ("MODBUS_PER_FRAME_STDERR", FILES["modbus"],
         "int f(void){ fprintf(stderr, \"[MODBUS_DECODE]\"); fflush(stderr); }\n"),
        ("EVENT_MONITOR_PHASE_STATE", FILES["event"],
         "typedef struct { uint64_t start[MAX_METERS]; } ctx_t;\n"),
        ("REPORT_EMPTY_BATCH_NO_DEQUEUE", FILES["report"],
         "static int _next_db(void) { if (*len == 0) return 0; }\n"),
        ("REPORT_SINGLE_FALLBACK_MISSING", FILES["report"],
         "static int _next_db(void) { _encode_batch(items, n, piid, body, cap, len); }\n"),
        ("NODE_DESTROY_DANGLING_REPORT_DB", FILES["node"],
         "void dcu_node_destroy(dcu_node_t *n) { dcu_storage_destroy(&n->storage); }\n"),
        ("GC_SYNC_ON_TIMER", FILES["sqlite"], GOOD_FILES[FILES["sqlite"]].replace(
            "(void)_gc_start_async(h->data)", "(void)sqlite_svc_gc_now(h->data)")),
        ("GC_NOT_OFFLOADED", FILES["sqlite"], GOOD_FILES[FILES["sqlite"]].replace(
            "uv_queue_work", "queue_sync")),
        ("FLUSH_SYNC_MUTATES_FLUSH_BUF", FILES["sqlite"], GOOD_FILES[FILES["sqlite"]].replace(
            "return _flush_batch_internal(svc, svc->db, svc->active_buf);",
            "svc->flush_buf = svc->active_buf; return 0;")),
        ("DESTROY_SKIPS_RETRY_BUF", FILES["sqlite"], GOOD_FILES[FILES["sqlite"]].replace(
            "if (svc->flush_buf->count > 0) {}", "")),
        ("FLUSH_IGNORES_SQL_ERRORS", FILES["storage"],
         "static int _dcu_storage_flush_locked(dcu_storage_t* s) {\n"
         "  sqlite3_exec(s->db, \"BEGIN;\", NULL, NULL, NULL);\n"
         "  s->cache_count = 0;\n"
         "  s->cache_count = 0;\n"
         "}\nint dcu_storage_trim_freeze(void) { return 0; }\n"),
        ("TRIM_REPREPARES", FILES["storage"], GOOD_FILES[FILES["storage"]].replace(
            "sqlite3_stmt* stmt = s->stmt_trim_freeze;",
            "sqlite3_stmt* stmt = NULL; sqlite3_prepare_v2(s->db, \"x\", -1, &stmt, NULL);")),
    ]
    failed = 0
    for code, rel, content in bad_cases:
        files = dict(GOOD_FILES)
        files[rel] = content
        found = [v[1] for v in check_files(files)]
        if code not in found:
            print(f"❌ [SELFTEST] {code} not reported (got {found})")
            failed += 1
    if not failed:
        print(f"✅ [SELFTEST] {len(bad_cases)} hot-path regression cases rejected")
    return 1 if failed else 0


def main():
    parser = argparse.ArgumentParser(description="Hot-path storage/event regression guard")
    parser.add_argument("--root", default=".", help="Repository root to check")
    parser.add_argument("--selftest", action="store_true", help="Run in-memory negative cases")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    root = os.path.abspath(args.root)
    files = load_files(root)
    missing = [rel for rel in FILES.values() if rel not in files]
    violations = check_files(files)
    for rel in missing:
        violations.append((rel, "MISSING_SOURCE", "required source file not found"))
    if violations:
        print(f"❌ {PREFIX} Found {len(violations)} violation(s):")
        for rel, code, message in violations:
            print(f"  - {rel} [{code}]: {message}")
        return 1
    print("✅ [HOT_PATH_REGRESSION] Hot-path invariants verified cleanly.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
