# IEMS G4 in-repo audit and gate evidence (2026-12-11)

Status: **in-repo audit complete; G4 gate NOT PASSED.** Every result below is
`Tested (synthetic)` unless it is a pure code/guard check. No `Verified` claim
is made; real inputs, the v3 authority bench and field hardware are `BLOCKED`
(ENDSTATE §4/§6, DEC-05).

- Worktree: `/home/power/worktrees/iems-g4-business`
- Branch: `feat/g4-business-platform`
- Audit base: `1f0d61f9` (merge of `origin/main` into `integration/iems-morning`)
- Build: `/tmp/edgec-build/iems-g4-business`, single-product IEMS closure,
  `-DCMAKE_BUILD_TYPE=Debug -DENABLE_WEB_BUILD=OFF`
- Authority: migration route §4 G4
  (`/home/power/worktrees/migration/IEMS-V3-MIGRATION-ROUTE-2026-12-02.md`),
  ADR-0018 (spec is the expected-value authority), ENDSTATE A5/A7.
- Prerequisite: TASK-POOL `IEMS-G4` depends on `IEMS-G3`; `IEMS-G3` is still
  `PROPOSED`, so G4 cannot close even if every in-repo item below is green.

G4 gate as written in the route:

> G4 范围内能力覆盖率 100%；shadow 差异 0；无 double-write。
> app 点可订阅、grant generation/回滚/掉电事务通过；DataHub 只 bulk 的入口拒绝测试通过。

## 1. Audit matrix

| G4 line | Verdict | In-repo implementation | Focused evidence |
| --- | --- | --- | --- |
| BESS aggregation | implemented (synthetic site profile) | `domain/iems_ess/src/iems_bess_aggregate.c`, private `struct iems_bess_s`; `targets/iems/app/iems_control_loop.c` (`iems_control_loop_bess_create`) | `test_iems_bess_aggregate` (V1-V15/P1-P10 incl. 10k property), `test_iems_bess_cycle`, `test_iems_bess_expansion_state`, `test_iems_bess_expansion_power` |
| Microgrid state machine | implemented (synthetic) | `domain/iems_ess/src/iems_tou_demand.c` (THRESHOLD latch state), `targets/iems/app/iems_microgrid_coordinator.c`, `targets/iems/app/iems_bess_expansion_state.c` | `test_iems_tou_demand`, `test_iems_coordinator_strategies`, `test_iems_energy_strategy`, `test_iems_bess_expansion_state` |
| Strategy suite | implemented | five-slot host/group and adapters: `targets/iems/app/iems_strategy_host.c`, `iems_strategy_group.c`, `iems_strategy_priority.c`, `iems_strategy_exec*.c`, `iems_pf_*.c`, `iems_ev_*.c` | `test_iems_strategy_host`, `_host_cfg`, `_group`, `_priority`, `_priority_cfg`, `_exec`, `_exec_io`, `_samples`, `test_iems_coordinator_strategies` |
| Alarm runtime | implemented with a synthetic rule table; the ack/silence/query management surface implements the **RATIFIED v1.0** Alarm Management Surface Contract (planner ruling 2026-12-13 §2: actor propagation, `core.alarm:write`, bounded archive retention); field hardware/`real_inputs` remain BLOCKED for gate, no `Verified` claim | `targets/iems/app/iems_alarm_registry.c`, `iems_alarm_state.c` (raise/ack/recover/suppress/resume), `iems_alarm_evaluator.c` (occurrence observer), `iems_alarm_management.c` (SQLite rows + id, archive retention), `iems_control_points.c` (management adapter), `infra/uds_rpc/src/rest_server.c` + `rest_uds_server.c` (routes + `X-Edge-Actor`), `go/cmd/edge-webd` (proxy actor + permissions); timer/observer wiring in `iems_app.c` | `test_iems_alarm_registry` (real zh_CN/en_US fixtures), `test_iems_alarm_startup`, `test_iems_alarm_state`, `test_iems_dido_alarm` (observer edges + initial reconcile), `test_iems_alarm_management` (state machine, persistence, retention, restart reconcile, REST/UDS + actor header) |
| Product point store | implemented | `components/data_plane/point_store/src/point_store.c`, `include/point_store.h`; IEMS assembly in `iems_node.c` (product 131072 + app 4096 slots) | `test_point_store` (layout, app region, dirty drain, stale, seqlock, snapshot/WAL) |
| ACL resolver | implemented; its 12-acceptance unit test is full-build-only | `components/data_plane/point_store/src/acl_resolver.c`; `components/edge_app_host/src/app_host_product_ports.c` wires resolve/snapshot; IEMS profile `targets/iems/mappings/iems_product_profile.c` | `test_acl_resolver` is in `tests/suites/full_only.cmake` (needs DCU profiles, not in the IEMS closure); IEMS resolution path is exercised by `test_iems_app_host_ports` (`app.demo.value`, product profile names) |
| app-manager registry | implemented | `components/edge_mgmt/src/edge_app_mgr.c`; IEMS adapter `targets/iems/app/iems_app_manager_adapter.c`; registry snapshots in `infra/storage/sqlite_adapters/src/edge_registry_snapshot.c` | `test_edge_app_mgr`, `test_rest_apps`, `test_iems_app_runtime`, `test_registry_snapshot` |
| Grant generation / rollback / power-loss | implemented | `infra/storage/sqlite_adapters/src/edge_authz_sqlite.c` (generation bump in the same transaction), `app_tx_sqlite.c`, `domain/app_governance/src/app_grant_cache.c` | `test_edge_authz_sqlite`, `test_app_grant_cache_zero_sql` (revoke bumps generation, old handle gets `DENIED_REVOKED`), `test_app_tx_crash` (SIGKILL before COMMIT leaves no rows and generation unchanged), `test_app_upgrade_grants`, `test_edge_app_mgr` crash-recovery grant tests |
| DataHub bulk-only boundary | implemented | `components/edge_core/src/datahub.c` rejects BATCH/REF through `stream_event_from_msg`; `ci/scripts/check_datahub_shadow_boundary.py` with empty `ci/baseline/datahub_shadow_boundary.txt` | guard clean on repo, good fixture passes, bad fixture fails with the documented violations; `test_datahub` now asserts BATCH/REF are rejected before any ring write |
| Double-write rejection / single writer | implemented | shadow hard gate in `iems_node.c` (`IEMS_WRITE_DENIED_SHADOW` on all control paths); c20 8005 sink rejects non-STRATEGY sources (`iems_node_apply_pcs_command`) | `test_iems_shadow_gate` (4 control paths denied, 0 execution calls, control mirror unchanged), `test_iems_pcs_sink` A10 (north rejected, strategy still single writer), `test_iems_control_loop`, `test_iems_execution_port` |
| Consumer: north | implemented | `targets/iems/app/iems_north_adapter.c` reads through `edge_latest_value_port_t`; event transport uses the DataHub ring (bulk) | `test_iems_dido_alarm`, `test_northbound_*`, `test_iems_north_accept_block` |
| Consumer: UI / Go | implemented | `targets/iems/app/iems_control_points.c` reads the point store for `/api/v1/points/latest`; `go/cmd/edge-webd` only proxies that UDS route and never touches `/dev/shm` or SQLite | `test_rest_apps`, `test_rest_uds` (full-only); new `test_iems_app_host_ports` case reads an app slot through the management port |
| Consumer: strategy | implemented | observe read port `iems_app.c` uses `iems_observe_read_latest` over the latest-value port | `test_iems_app_observe`, `test_iems_app_observe_app` |
| Consumer: MCP | implemented (persisted-store view; live cross-process read BLOCKED) | `targets/iems/app/iems_mcp_session.c` rebuilds the IEMS point-store layout over the daemon's persisted snapshot/WAL (`EDGE_SNAP_PATH`/`EDGE_WAL_PATH`, same defaults as `iems_app.c`); `targets/iems/app/iems_cli.c` injects `edge_mcp_point_store_tool_port` into its dispatcher and clears `write_tag`, so the CLI never reports a write to its disposable view and the daemon stays the single writer. The store is process-private, so values are the daemon's last fsynced WAL tick (<=1 s), not a live cross-process read. | `test_iems_mcp_session` (snapshot + WAL value read back through `datahub_read_tags`, product metadata, missing tag `not_found`, write rejected without a port); `test_mcp_dispatcher` (no-port read stays `not_found`) |
| App point subscribable | implemented | app slots live in the same `point_store` and dirty drain; the management port reads the same slots. App-to-app subscription remains denied by A7/DEC-14 (`app_host_product_ports.c`). | new `test_iems_app_host_ports` case: write an app slot, drain a subscriber with that handle, read it back via `iems_control_points_latest_json` |
| App point history keying and storage | implemented (synthetic) | contract in `components/edge_mgmt/include/edgeos/point_history.h` / `src/point_history.c`; storage in `infra/storage/sqlite_adapters/src/app_point_history_sqlite.c` (separate DB file, `app_point_history` + `app_point_history_1m`, dedup key `(app_id, point_name, contract_version, source_ts, seq)`); `host_publish` in `components/edge_app_host/src/app_host_product_ports.c` queues only `latest+history` points from the in-memory grant snapshot; `iems_app_runtime_create` opens `<control db>.history` | `test_app_point_history` (append/query/reopen, dedup, retention, quota, 1m last-good, kill-before-COMMIT rollback), `test_iems_app_host_ports` history case (host publish writes, latest-only point skipped), `test_app_backfill`; see `docs/evidence/IEMS-G4/app-point-history.md` |
| Capability coverage 100% | **BLOCKED** | no G4 coverage artifact; G3 prerequisite is still `PROPOSED`; real v3 authority/inputs absent | see §3 |
| Shadow diff 0 | **BLOCKED** | requires the bench with v3 authoritative and EdgeC shadow for each G4 capability | see §3 |
| Field hardware | **BLOCKED** | PCS/BMS/fire panel/relays/meters/ESAM not in CI | see §3 |

## 2. Proven in-repo items

Build (focused IEMS closure):

```sh
cmake /home/power/worktrees/iems-g4-business -GNinja \
  -DEDGEC_PRODUCT=iems -DCMAKE_BUILD_TYPE=Debug -DENABLE_WEB_BUILD=OFF
ninja -j2 <focused test targets>
```

Result: build exit 0. `check_build_warnings.py` on the focused build log:
`✅ No new violations. 0 tracked debt item(s) remain pinned.` (all 39 raw
warnings are in `.local/` or `third-party/`, which the guard ignores).

Focused ctest, run sequentially with `--output-on-failure`:

```sh
# Main G4 group (33 tests). This first run passed 32/33; test_iems_app_runtime
# failed because the app-host target had not been built, not because of code.
ctest --output-on-failure -R '^(test_app_backfill|test_app_grant_cache_zero_sql|test_app_host_server|test_app_points|test_app_tx_crash|test_app_upgrade_grants|test_datahub|test_iems_alarm_registry|test_iems_alarm_startup|test_iems_alarm_state|test_iems_app_host_ports|test_iems_app_runtime|test_iems_bess_aggregate|test_iems_bess_cycle|test_iems_bess_expansion_power|test_iems_bess_expansion_state|test_iems_business_engines|test_iems_control_loop|test_iems_coordinator_strategies|test_iems_dido_alarm|test_iems_energy_strategy|test_iems_execution_port|test_iems_node|test_iems_pcs_sink|test_iems_shadow_gate|test_iems_strategy_exec|test_iems_strategy_group|test_iems_strategy_host|test_iems_strategy_host_cfg|test_iems_strategy_priority|test_iems_tou_demand|test_point_store|test_rest_apps)$'

# Build the missing app-host dependency, then rerun the one failed test.
ninja -j2 app-host
ctest --output-on-failure -R '^test_iems_app_runtime$'          # 1/1 passed

# Grant/registry/stream/observe groups.
ctest --output-on-failure -R '^(test_edge_app_mgr|test_edge_authz_sqlite)$'          # 2/2
ctest --output-on-failure -R '^(test_registry_snapshot|test_stream_batch_ownership|test_domain_app_governance|test_iems_strategy_samples)$'  # 4/4
ctest --output-on-failure -R '^(test_iems_app_observe|test_iems_app_observe_app|test_iems_control_route_e2e)$'  # 3/3
ctest --output-on-failure -R '^test_mcp_dispatcher$'                                  # 1/1
```

Final result: **43/43 distinct focused tests passed**, 0 failed. Gate-specific
cases:

- `test_iems_shadow_gate`: all four control paths denied under shadow, execution
  port calls 0, control mirror values unchanged; normal mode reaches the port once.
- `test_iems_pcs_sink` A10: a north 8005 source is rejected while the strategy
  sink stays the single writer; `test_iems_node`/`test_iems_execution_port`
  cover the same aggregate write path.
- `test_app_tx_crash`: SIGKILL before COMMIT leaves `app_registry`, `app_point`,
  `app_grant` and `grant_generation` untouched; a normal transaction commits all
  together and rollback leaves no rows.
- `test_app_grant_cache_zero_sql`: revoke bumps the generation, an already
  resolved handle gets `DENIED_REVOKED`, and the hot path executes zero SQL.
- `test_edge_app_mgr`: upgrade crash recovery restores the full grant sidecar;
  downgrade/rollback and uninstall transaction tests pass.
- `test_datahub` (new case): BATCH and REF are rejected before any ring write;
  a SCALAR publish still increments `total_writes`.
- `test_iems_app_host_ports` (new case): an app slot write is delivered to a
  dirty-drain subscriber with the app handle and is read back through
  `iems_control_points_latest_json`.
- `test_app_backfill`: the history source is queried with
  `app_id="app.demo"`, `contract_version="cv1"` and `point=NULL`; dedup is by
  `(point_name, source_ts, seq)`.
- `test_mcp_dispatcher` (new case): with no read port,
  `datahub_read_tags` reports `value=null, status=not_found` instead of `0.0`.
- `test_iems_alarm_registry/startup/state/dido_alarm`, `test_point_store`,
  `test_rest_apps`: registry real-file counts, startup fail-closed, raise/
  recover/ack/suppress, app region/dirty drain/WAL, and app API transactions.

DataHub bulk-only guard (run after the source/test edits):

```sh
python3 ci/scripts/check_datahub_shadow_boundary.py --root .
python3 ci/scripts/check_datahub_shadow_boundary.py --root tests/guards/fixtures/good_datahub_shadow_boundary
python3 ci/scripts/check_datahub_shadow_boundary.py --root tests/guards/fixtures/bad_datahub_shadow_boundary
```

Result: repo clean (0 pinned legacy shadow calls), good fixture exit 0, bad
fixture exit 1 with the five expected violations (direct shadow read/write,
count growth, stale entries). This is the "DataHub only bulk entry rejects"
evidence in-repo.

App point history slice (2026-12-12, worktree
`/home/power/worktrees/iems-g4-point-history`, branch
`fix/g4-app-point-history`, base `fa9a6c8e`). Focused build and tests only; the
full regression was deliberately not rerun:

```sh
ninja -j1 test_app_backfill test_app_point_history test_iems_app_host_ports
flock /tmp/edgec-ctest.lock ctest --output-on-failure \
  -R '^(test_app_backfill|test_app_point_history|test_iems_app_host_ports)$'
```

Result: build exit 0; 3/3 test binaries passed (`test_app_point_history` 7/7,
`test_app_backfill` 3/3, `test_iems_app_host_ports` 8/8). SRP, doc-reference
and build-warning guards green. Details, tables and the design ambiguities
recorded as ISSUES are in `docs/evidence/IEMS-G4/app-point-history.md`.

MCP product tool-port slice (2026-12-12, worktree
`/home/power/worktrees/iems-g4-mcp-alarm`, branch `fix/g4-mcp-alarm`, base
`b9cb8ea3`). Focused build and tests only; the full regression was deliberately
not rerun:

```sh
cmake -S . -B /tmp/edgec-build/iems-g4-mcp-alarm -GNinja \
  -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
ninja -j1 iems-cli test_iems_mcp_session test_mcp_dispatcher \
  test_iems_alarm_state test_iems_alarm_registry test_iems_alarm_startup \
  test_iems_dido_alarm test_iems_app_host_ports test_rest_apps
flock /tmp/edgec-ctest.lock ctest --output-on-failure -R \
  '^(test_mcp_dispatcher|test_iems_mcp_session|test_iems_alarm_state|test_iems_alarm_registry|test_iems_alarm_startup|test_iems_dido_alarm|test_iems_cli_mcp|test_iems_app_host_ports|test_rest_apps)$'
```

Result: build exit 0 (489/489 steps, no repo-source warnings); 9/9 focused
tests passed (`test_iems_mcp_session`, `test_mcp_dispatcher`,
`test_iems_alarm_state`, `test_iems_alarm_registry`, `test_iems_alarm_startup`,
`test_iems_dido_alarm`, `test_iems_cli_mcp`, `test_iems_app_host_ports`,
`test_rest_apps`). SRP, composition-root budget, doc-reference and
build-warning guards green; see §4 for the remaining live-MCP limits and the
unratified alarm-management surface.

Alarm management surface slice (2026-12-12, worktree
`/home/power/worktrees/iems-alarm-mgmt`, branch `fix/alarm-mgmt-surface`, base
`ca8e3c8a`). Focused Debug `iems` build and tests only; the full regression was
deliberately not rerun:

```sh
cmake -S . -B /tmp/edgec-build/iems-alarm-mgmt -GNinja \
  -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
ninja -j1 iems test_iems_alarm_management test_iems_alarm_state \
  test_iems_alarm_registry test_iems_alarm_startup test_iems_dido_alarm \
  test_iems_app_host_ports test_rest_apps
flock /tmp/edgec-ctest.lock ctest --output-on-failure -R \
  '^(test_iems_alarm_management|test_iems_alarm_state|test_iems_alarm_registry|test_iems_alarm_startup|test_iems_dido_alarm|test_iems_app_host_ports|test_rest_apps)$'
```

Result: build exit 0 (482/482 steps, no repo-source warnings); 7/7 focused
tests passed (59 cases: `test_iems_alarm_management` 5,
`test_iems_alarm_state` 9, `test_iems_alarm_registry` 14,
`test_iems_alarm_startup` 5, `test_iems_dido_alarm` 7,
`test_iems_app_host_ports` 8, `test_rest_apps` 11). `go test ./cmd/edge-webd`
passed. SRP, composition-root budget, doc-reference and build-warning guards
green. This is the §4 item 4 proposal implemented; operator ratification is
pending and the gate verdict is unchanged.

## 3. BLOCKED items (real inputs, bench, hardware)

1. **Real site inputs are missing.** `DEC-05-INPUT-EXEMPTION-2026-12-11.md`
   is `PROPOSED` and unsigned. E-01..E-10 accept synthetic stand-ins only
   (templates, north maps, alarm_def); N-01..N-16 have no replacement and keep
   the corresponding capabilities unverified. Synthetic files must not be
   counted as real inputs or as `Verified` (ENDSTATE §4/§6).
2. **G3 prerequisite not passed.** TASK-POOL row `IEMS-G4` depends on
   `IEMS-G3` (devices and northbound), which is still `PROPOSED`. MQTT broker,
   OPC UA history/multi-client, IEC104 control point table/clock sync and real
   24-vendor traces remain external.
3. **Shadow diff 0 and coverage 100%** need the bench in route §7: v3
   authoritative, EdgeC read-only/shadow, per-capability old/shadow/new, with
   real v3 traces or a real site. The in-repo evidence is synthetic and only
   proves the local logic/guards.
4. **Field hardware:** real PCS/BMS/fire panel/relay/ESAM/meter behavior,
   timing and calibration are not in CI; HIL/EMC/type tests remain `BLOCKED`.

## 4. Remaining in-repo gaps (ISSUES)

1. **MCP live surface:** resolved in-repo for the CLI consumer (2026-12-12,
   branch `fix/g4-mcp-alarm`): `iems_cli.c` now injects
   `edge_mcp_point_store_tool_port` over a product-store view loaded from the
   daemon's persisted snapshot/WAL, and the view is read-only. Remaining limit:
   the point_store is process-private and no product MCP transport exists, so a
   live daemon-session read is still out of reach (the CLI sees the last fsynced
   WAL tick). A daemon-hosted MCP transport and its grant enforcement remain an
   open design decision, not silently added here. The read path never fabricates
   a value when the port or tag is absent.
2. **App point history storage:** resolved in-repo for this slice (2026-12-12,
   branch `fix/g4-app-point-history`); see
   `docs/evidence/IEMS-G4/app-point-history.md`. Design ambiguities (audit sink
   for retention deletes, quota versus in-retention raw, product-profile
   overrides) are recorded there as ISSUES, not silently decided.
3. **ACL resolver acceptance tests:** the 12 checks in
   `docs/design/app-platform/10-product-points.md` §8 live in
   `tests/test_acl_resolver.c`, which is full-build-only because it links the
   DCU profiles. The IEMS closure exercises the resolver through
   `test_iems_app_host_ports`, but the standalone acceptance test was not run
   here.
4. **Alarm ack/suppress/query management surface: Alarm Management Surface
   Contract v1.0 is RATIFIED** by `/home/power/worktrees/planner/DECISIONS-2026-12-13.md`
   §2 with all eight parameters pinned. The implementation landed on
   2026-12-13 in worktree `/home/power/worktrees/iems-alarm-ratification-v1`,
   branch `feat/iems-alarm-ratification-v1`, base `d0ea921d`: authenticated
   `s.Username` is forwarded over UDS as `X-Edge-Actor` (sanitized
   `[A-Za-z0-9._@-]{1,63}`, invalid/missing falls back to `local`, header block
   only) and persisted as `ackBy`; `/api/v1/auth/me` and the login payload
   carry `permissions: ["core.alarm:write"]` for admin/operator (`[]` for
   viewer); cleared archive rows are pruned on recover at 10,000 rows or 90
   days; and the initial startup reconciliation moves `lastAt` without
   bumping `count`, so a restart while silenced cannot double-bump. The five
   columns below are unchanged in intent and now backed by the ratified
   parameters. Tests, decisions and remaining limits are in
   `docs/evidence/IEMS-G4/alarm-management.md`. Field hardware, site PKI and
   `real_inputs` remain **BLOCKED**: the management item is `Tested
   (synthetic)` and no result here is upgraded to `Verified`. The ratified
   five-column surface:

   | 栏 | 提案 |
   | --- | --- |
   | 业务规则 | Query returns current alarm rows newest-first. Ack applies only to an active unacked row and sets `acked`. Silence applies to a `(source, code)` for `durationMinutes`; same-code raises inside the window increment `count` without adding a row. Unsilence ends the window. Recover keeps the row as history. |
   | 不变量 | Alarm mutations never touch measurements or control paths; shadow mode and the single strategy writer stay unchanged. Ack/silence are idempotent and never duplicate rows. A silenced alarm stays visible to query (`state=silenced`). Only an alarm that exists can be acked/silenced. |
   | 可观测输出 | `GET /api/v1/alarms?limit=N` -> `{items:[{id,ts,level,source,code,message,state,count,lastAt,silencedUntil,ackBy,ackAt}]}`; `POST /api/v1/alarms/{id}/ack` (empty body) -> updated item; `POST /api/v1/alarms/{id}/silence` (`{durationMinutes}`) -> updated item; `POST /api/v1/alarms/{id}/unsilence` -> updated item; `GET /api/v1/alarms/archive?limit=N` -> `{items:[...]}`. Errors `{code,message}`: unknown id 404, bad duration 400, missing permission 403. |
   | 验收判据 | raise -> query `state=active`; ack -> `state=acked`, `ackBy`/`ackAt` set, a second ack is a no-op; silence 30 -> `silencedUntil = now+30m`, a same-code raise increments `count` and adds no row, query still returns the row; unsilence clears the window; restart persistence is asserted only after the storage decision is made. |
   | 非目标 | WebSocket alarm push, archive/CSV export (web-only today), real `alarm_def` rule content, control actions, MCP alarm tools. |

   Ratified parameters (planner §2): rows live in a dedicated SQLite file
   `iems-alarm.db` beside the product database; `id` is SQLite AUTOINCREMENT
   rendered as a decimal string; `source`/`message`/`level` come from the
   `alarm_def` `entityTypeDisplay`/`alarmInfo`/`severityDisplay` with the
   pinned severity mapping, over-cap strings rejected and logged; the actor is
   `s.Username` over `X-Edge-Actor` with `local` fallback; permissions are
   `core.alarm:write` for admin/operator; query defaults are limit 50 / max
   1000 with ISO-8601 UTC timestamps; archive retention is 10,000 rows / 90
   days on recover. Remaining limits: WebSocket/CSV/MCP alarm surfaces stay
   non-goals, and the dedicated alarm database is not yet in product
   backup/restore scope (planner §2 item 7 makes that a future product scope
   item, not a v1.0 change).
5. **App point naming for UI:** the management read is handle-based
   (`/api/v1/points/latest?handles=`); there is no name-addressed app point
   endpoint. The registry snapshot exposes slots to the management plane, so
   the UI can discover them, but the design says slots are infra IDs.

## 5. Verdict

- In-repo G4 business/platform pieces are implemented and focused tests cover
  them, including app point history storage and the MCP persisted-store view
  (both synthetic). Live daemon-session MCP reads remain an ISSUE; the alarm
  management surface implements the RATIFIED v1.0 contract, but its evidence
  is synthetic only, so it stays BLOCKED for gate purposes (`Verified` is not
  claimed), as noted in §4.
- **G4 gate: NOT PASSED.** Coverage 100%, shadow diff 0 and `Verified` require
  G3, real inputs and the v3 authority bench; they are `BLOCKED`, not green.
- Overall: **ISSUES + BLOCKED**. Synthetic-only evidence is not a gate pass.
