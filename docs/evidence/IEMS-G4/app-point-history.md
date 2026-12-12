# IEMS G4 app point history evidence (2026-12-12)

Status: in-repo implementation complete for this slice. Every result below is
`Tested (synthetic)`; no `Verified` claim is made. Real hardware, the v3
authority bench and real site inputs remain `BLOCKED` (ENDSTATE §4/§6, DEC-05).

- Worktree: `/home/power/worktrees/iems-g4-point-history`
- Branch: `fix/g4-app-point-history`
- Base: `fa9a6c8e` (`integration/iems-morning`, based on `main` `1481cf7b`)
- Build dir: `/tmp/edgec-build/iems-g4-point-history` (Ninja, Debug,
  `-DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF`,
  `-DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3`)
- Logs: `/home/power/worktrees/logs/iems-g4-point-history/`
- Design authority: `docs/design/app-platform/06-data-and-configuration.md`
  (app point history paragraph, 2026-11-09 decided).

## 1. What was implemented

Storage adapter (new):

- `infra/storage/sqlite_adapters/include/app_point_history_sqlite.h`
- `infra/storage/sqlite_adapters/src/app_point_history_sqlite.c`

Design 06 says app point history lives in its own database, separate from the
control database. The adapter owns one database file (the IEMS composition
root opens `<control db>.history`), one writer connection and one reader
connection, so no history SQL runs on the control connection (D-11).

- Tables, created with `CREATE TABLE IF NOT EXISTS` and `PRAGMA user_version=1`:
  - `app_point_history(app_id, point_name, contract_version, source_ts, seq,
    value, quality)`, primary key
    `(app_id, point_name, contract_version, source_ts, seq)` — this is the
    contract dedup key with `app_id`/`contract_version` fixed per backfill.
  - `app_point_history_1m(app_id, point_name, contract_version, bucket_ts,
    source_ts, seq, value, quality)`, primary key
    `(app_id, point_name, contract_version, bucket_ts)`.
- Write path: `app_point_history_append()` enqueues only; a product-process
  writer thread commits in one `BEGIN IMMEDIATE`/`COMMIT` transaction at most
  every second (200 rows per commit), with WAL and `synchronous=NORMAL`, so a
  power loss loses at most the queued second. The thread is lowered to nice 10.
- Dedup: `INSERT OR IGNORE` on the primary key; re-appending the same
  `(app_id, point_name, contract_version, source_ts, seq)` is one row.
- Retention/quota (hourly on the writer thread, or called directly):
  raw 7 days, 1-minute rows 90 days; per-app 128 MiB, global 1 GiB. Over quota
  deletes oldest raw rows first, then oldest 1-minute rows, deleting only as
  many oldest rows as needed. Pruned row count is exposed.
- 1-minute rollup (hourly): for each complete minute bucket, the last sample
  whose quality is good (0) is written with `INSERT OR REPLACE`; no averaging
  and a bucket with no good sample produces no 1-minute row. Idempotent.
- Source port: `app_point_history_source()` fills the existing
  `edge_history_source_t` contract (`app_id` + `contract_version`, newest first
  by `source_ts DESC, seq DESC`, `point == NULL` selects all points, opaque
  cursor). The `edgeos/point_history.h` contract is unchanged.
- Crash seam: `app_point_history_set_crash_before_commit()` makes the next
  commit `_exit(13)` after the inserts and before `COMMIT`; SQLite rolls the
  transaction back on reopen.

Host write on `point_publish`:

- `components/edge_app_host/src/app_host_product_ports.c` now queues history
  from the shared, product-independent `host_publish` after a successful
  publish, only when the point's manifest retention is `latest+history`.
  Contract version and retention come from the in-memory grant snapshot (new
  `app_grant_cache_point_meta()`), so the publish path still runs zero SQL.
- The host assigns the ordering `seq` (`app_host_product_ctx_t.publish_seq`);
  a zero `source_ts` falls back to CLOCK_REALTIME milliseconds. Host quality
  (good=0, bad=1, uncertain=2) is mapped to the domain order (good=0,
  uncertain=1, bad=2) before storage.
- `targets/iems/app/iems_app_runtime.c` opens the history database next to the
  control database and injects the sink through
  `iems_app_host_ctx_t.point_history`. The DCU product leaves the sink unset.
- `infra/storage/edge_infra_storage/sqlite_service.c` gained a read-only
  `sqlite_svc_db_path()` getter so the composition root can derive the history
  file path without a new config knob.

## 2. Commands and results

Build (focused targets only; the task explicitly does not rerun the full
regression):

```sh
cmake -S /home/power/worktrees/iems-g4-point-history \
      -B /tmp/edgec-build/iems-g4-point-history -GNinja \
      -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
      -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
ninja -j1 test_app_backfill test_app_point_history test_iems_app_host_ports \
  > /home/power/worktrees/logs/iems-g4-point-history/build-tests.log 2>&1
```

Result: configured and built exit 0.

Sequential focused ctest (shared `/dev/shm` fixed segments are cross-session,
so every run is covered by `flock`):

```sh
flock /tmp/edgec-ctest.lock ctest --output-on-failure \
  -R '^(test_app_backfill|test_app_point_history|test_iems_app_host_ports)$'
```

Result: 3/3 test binaries passed — `test_app_backfill` 3/3 cases,
`test_app_point_history` 7/7 cases, `test_iems_app_host_ports` 8/8 cases.

New `test_app_point_history` cases:

| Case | What it proves |
| --- | --- |
| `test_append_query_and_reopen` | append/query newest-first, point filter, cursor paging, and persistence after close/reopen |
| `test_dedup_key` | the `(app, point, contract, ts, seq)` key never duplicates, across two commits |
| `test_downsample_keeps_last_good` | 1-minute bucket keeps the last good sample, skips a later bad sample and bad-only buckets, and is idempotent |
| `test_retention_raw_and_minute` | raw expires at 7 days / configured value while the 1-minute row survives its longer retention |
| `test_quota_per_app_deletes_oldest_raw` | per-app quota trims only the oldest raw rows and keeps the newest |
| `test_quota_global_deletes_oldest_raw` | global quota trims oldest raw rows across apps |
| `test_crash_before_commit_rolls_back` | child exits 13 after inserts and before COMMIT; reopen shows exactly the previously committed row |

`test_iems_app_host_ports` new case
`test_host_ports_publish_writes_history`: a `latest+history` app point
published through the real host port produces one history row with the point's
contract version; a `latest` point produces none.

`test_app_backfill` is unchanged and still passes (the history source contract
was not modified).

## 3. Guards

```sh
python3 ci/scripts/check_single_responsibility.py --root .
python3 ci/scripts/check_doc_references.py --root .
python3 ci/scripts/check_build_warnings.py \
  --log /home/power/worktrees/logs/iems-g4-point-history/build-tests.log --root .
```

Result: SRP guard green; doc-reference guard green; build-warning guard green
on the focused build log (third-party/`.local` warnings are ignored by the
guard as before).

## 4. ISSUES (design ambiguity, implemented part only)

1. **Deletion audit is not written.** Design 06 says retention/quota deletion
   writes an audit record. The repository has no app-history audit sink or
   table; the adapter exposes `app_point_history_pruned_rows()` but writes no
   audit row. Wiring audit is left to the audit owner.
2. **Quota versus "do not silently drop in-retention raw".** Design 06 both
   requires a hard 128 MiB/1 GiB quota and says in-retention raw must not be
   silently dropped. With no alert sink, the adapter enforces the quota by
   trimming the oldest raw rows even when they are inside the 7-day window and
   reports the pruned count. The alert/audit half is not implemented.
3. **Product-profile override is supported but not loaded.** The adapter
   accepts `app_point_history_policy_t` at open (defaults are the design
   values); no product profile loader or Edge-Ops tighten-only path is wired.
4. **"last/good" interpretation.** Implemented as the last sample with
   quality good in each minute; a bucket with no good sample produces no
   1-minute row. The alternative reading (last sample with its quality even if
   bad) was not chosen; recorded here instead of silently deciding.
5. **Uninstalled marker.** Design 06 says history survives uninstall and
   queries mark it "uninstalled". The storage table has no registry link, so
   that query marking is not implemented in this slice.
6. **15-minute/2-year tier** is explicitly out of v1 scope in design 06 and is
   not implemented.
7. The history database path is derived as `<control db>.history` by the IEMS
   composition root because the repository has no separate app-data database
   abstraction yet (`app_kv` also lives in the control DB today). Moving both
   into a shared data DB later changes only the composition-root path.

## 5. Verdict for this slice

The in-repo storage half of G4 app point history is implemented and covered by
focused, synthetic tests: table/migration, host `point_publish` write, dedup
key, retention/quota, 1-minute last-good downsampling, reopen and
kill-before-COMMIT rollback. This does not change the G4 gate verdict: coverage
100%, shadow diff 0 and `Verified` remain `BLOCKED` on G3, real inputs and the
v3 authority bench.
