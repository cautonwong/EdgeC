# IEMS-G4 alarm management surface — ratified contract v1.0

- Date: 2026-12-13
- Worktree: `/home/power/worktrees/iems-alarm-ratification-v1`
- Branch: `feat/iems-alarm-ratification-v1`
- Base: `d0ea921d`
- Authority: `/home/power/worktrees/planner/DECISIONS-2026-12-13.md` §2 —
  Alarm Management Surface Contract v1.0, **RATIFIED**.
- Status: **contract RATIFIED v1.0; all eight parameters pinned.** The
  proposal implementation from 2026-12-12 is completed with actor propagation,
  session permissions, bounded archive retention and restart reconciliation.
  The G4 gate is still **NOT PASSED**: site hardware, field templates, site PKI
  and `real_inputs` remain **BLOCKED**, every result here is
  `Tested (synthetic)`, and nothing is upgraded to `Verified`.

## Ratified parameters (planner §2)

1. **Field origins & severity map.** `entityTypeDisplay` -> `source`,
   `alarmInfo` -> `message`, `severityDisplay` -> `level`
   (`严重/Critical->critical`, `重要/Major->major`, `一般/Minor->minor`,
   `警告/Warning->warning`, `提示/Info/empty/unknown->info`). Over-cap strings
   are rejected and logged, never silently truncated.
2. **Actor identity & permissions.** `edge-webd` forwards the authenticated
   `s.Username` over UDS as `X-Edge-Actor`, sanitized to
   `[A-Za-z0-9._@-]{1,63}`; a client-supplied HTTP header is never trusted and
   is overwritten by the session username. The C REST server parses the actor
   from the header block only (never the body), validates the same charset and
   length, falls back to `local` when missing or invalid, and persists the
   value as `ackBy`. The login payload and `GET /api/v1/auth/me` publish
   `permissions: ["core.alarm:write"]` for admin/operator and `[]` for viewer,
   matching the existing 403 role gate so `AlarmsView.vue` `canAck` works.
3. **Silence window across recover.** An open `(source, code)` window covers
   re-raised rows until `silencedUntil` expires or `unsilence` clears it.
4. **`count` semantics.** `count = 1` on fresh insert; `+1` only on a live
   raise inside an open silence window. The initial startup reconciliation
   moves `lastAt` without bumping `count` while silenced.
5. **Query defaults & ordering.** Default `limit=50`, max `1000`; active rows
   ordered `last_at_ms DESC, id DESC`; archive ordered `id DESC`; ISO-8601 UTC
   timestamps (`YYYY-MM-DDTHH:MM:SS.sssZ`).
6. **Archive route & non-goals.** `GET /api/v1/alarms/archive?limit=N` returns
   JSON archive rows. CSV export, WebSocket alarm push, real `alarm_def`
   content, control actions and MCP alarm tools stay explicit v1.0 non-goals.
7. **Storage placement.** Dedicated `iems-alarm.db` beside `iems.db` (isolated
   from telemetry schema; included in future product backup/restore scope).
8. **Bounded archive retention.** Cleared rows (`active = 0`) are pruned on
   `iems_alarm_store_recover()` at 10,000 rows or 90 days
   (`last_at_ms < now_ms - 90d`), whichever triggers first, so
   `iems-alarm.db` cannot grow unboundedly on eMMC.

## Implementation

The contract is implemented by:

- `targets/iems/app/iems_alarm_management.{h,c}` — SQLite rows, identity
  `(source, code)`, monotonic `AUTOINCREMENT` id, archive retention, and
  `iems_alarm_store_reconcile_raise()` for the initial restart reconcile.
- `targets/iems/app/iems_alarm_evaluator.{h,c}` — the observer's first
  `raised` call carries `initial=true`; later false->true edges are live.
- `targets/iems/app/iems_app.c` — the composition root routes an initial
  raise to `reconcile_raise` and a live raise to `raise`.
- `targets/iems/app/iems_control_points.c` — ack adapter persists `ackBy`.
- `infra/uds_rpc/src/rest_server.c` + `rest_uds_server.c` — route parsing,
  status mapping, `X-Edge-Actor` header-block parsing and `local` fallback.
- `go/cmd/edge-webd/{server.go,udsclient.go}` — session actor forwarding,
  sanitization and `core.alarm:write` permissions.

## Behaviour

- Identity is `(source, code)`; at most one current row exists per pair.
- `raise`: inserts the current row or updates `lastAt`. `count` increments only
  when the row is inside an open silence window, so a repeated poll cannot
  inflate it. The evaluator reports the first evaluation and then condition
  edges only.
- `reconcile_raise` (initial startup only): an existing current row only moves
  `lastAt`, so a process boot while the row is silenced does not double-bump
  `count`; a missing row is inserted exactly like a fresh raise.
- `ack`: applies only to an active unacked row; sets `acked`, `ackBy`, `ackAt`.
  `ackBy` is the sanitized session actor (`local` for local UDS callers without
  a header). A second ack is a 200 no-op. Ack on a silenced or cleared row is a
  no-op.
- `silence` (`durationMinutes`): sets `silencedUntil = now + duration`; the row
  stays visible with `state=silenced`; a same-code live raise inside the window
  increments `count` and adds no row. `unsilence` clears the window and
  restores `acked`/`active`.
- `recover`: keeps the row as history (`active=0`); current query stops
  returning it, archive returns `state=cleared`. Recover also prunes cleared
  rows older than 90 days, then trims the archive to the newest 10,000 rows.
- The evaluator's observer is wired only when the store opened.
- Alarm mutations never call a measurement or control path; the slice touches
  only its own SQLite file. `control_write_denial` is not consulted.

## Routes

| Method / path | Result |
| --- | --- |
| `GET /api/v1/alarms?limit=N` | `{items:[...]}` newest-first; default 50, max 1000 |
| `POST /api/v1/alarms/{id}/ack` | updated item; persists `ackBy` from `X-Edge-Actor` |
| `POST /api/v1/alarms/{id}/silence` `{"durationMinutes":N}` | updated item |
| `POST /api/v1/alarms/{id}/unsilence` | updated item |
| `GET /api/v1/alarms/archive?limit=N` | `{items:[...]}` recovered rows |

Item fields: `id, ts, level, source, code, message, state, count, lastAt,
silencedUntil, ackBy, ackAt`. Times are ISO-8601 UTC strings. Error envelopes
carry `code`/`message`: unknown id 404, bad duration 400, store unavailable
503; `edge-webd` answers 403 (existing role gate) before the product socket
when the session role may not write alarms.

## Files

- `targets/iems/app/iems_alarm_management.{h,c}` — SQLite store, state
  machine, retention, restart reconcile.
- `targets/iems/app/iems_control_points.c` — JSON management adapter.
- `infra/uds_rpc/src/rest_server.c`, `rest_uds_server.c`, `rest_internal.h` —
  routes and `X-Edge-Actor` propagation.
- `components/edge_io/include/rest_control_port.h` — consumer-defined port.
- `targets/iems/app/iems_alarm_evaluator.{h,c}` — occurrence observer with
  initial-reconcile flag.
- `targets/iems/app/iems_app.c` — observer wiring and reconcile dispatch.
- `go/cmd/edge-webd/{server.go,udsclient.go,server_test.go}` — proxy,
  permissions and actor tests.
- `tests/test_iems_alarm_management.c`, `tests/test_iems_dido_alarm.c` —
  store, retention, restart, UDS wire and observer tests.

## Remaining limits

- Site hardware, field templates, site PKI and `real_inputs` are **BLOCKED**;
  all evidence here is `Tested (synthetic)` and is not `Verified`.
- WebSocket/CSV/MCP alarm surfaces remain v1.0 non-goals.
- The dedicated `iems-alarm.db` is not yet in product backup/restore; planner
  §2 item 7 puts it in future product backup/restore scope.

## Verification

Release and ASAN focused runs on base `d0ea921d` (logs in
`/home/power/worktrees/logs/iems-alarm-ratification-v1/`).

```
cmake -S . -B /tmp/edgec-build/iems-alarm-rat-release -GNinja \
  -DCMAKE_BUILD_TYPE=Release -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
ninja -j4 iems test_iems_alarm_management test_iems_dido_alarm \
  test_rest_apps test_iems_app_host_ports
ctest --output-on-failure -R \
  '^(test_iems_alarm_management|test_iems_dido_alarm|test_rest_apps|test_iems_app_host_ports)$'
```

Result: build exit 0; 4/4 focused binaries passed under `flock` (34 cases:
`test_iems_alarm_management` 7, `test_iems_dido_alarm` 8, `test_rest_apps` 11,
`test_iems_app_host_ports` 8); `check_build_warnings.py --log` reports 0 new
(first-party) warnings. Logs:
`logs/iems-alarm-ratification-v1/{build-release,ctest-release,build-warnings-release}.log`.

ASAN + LSan focus (`-DENABLE_ASAN=ON`) over the same four binaries. Result:
ASAN build exit 0, 4/4 focused tests pass (34 cases) under the project's ASAN
`ctest` environment. Forcing LSan (`ASAN_OPTIONS=detect_leaks=1`) leaves
`test_iems_alarm_management` (7) and `test_iems_dido_alarm` (8) leak-clean;
the two untouched suites still report pre-existing test-harness leaks
(`tests/test_rest_apps.c` test bodies and `iems_app_host_ports_init`), and
the repo disables LSan for tests in `tests/CMakeLists.txt:88`, so those are
recorded as an ISSUE rather than fixed here. Logs:
`logs/iems-alarm-ratification-v1/ctest-asan.log` plus the per-binary
`*-asan-direct.log` files.

Other gates: `go test -race -count=1 ./cmd/edge-webd` PASS;
`ci/scripts/run_guard_selftest.py` PASS (all 70 guards live/refuted);
`ci/scripts/check_global_state_placement.py --root . --build
/tmp/edgec-build/iems-alarm-rat-release` PASS (246 objects, 0 new);
`ci/scripts/check_build_warnings.py` PASS (0 new).

Covered by `test_iems_alarm_management`: raise/ack/silence/unsilence/recover,
idempotent ack, invalid duration, unknown/archived ids, count growth inside a
silence window, restart persistence with a monotonic id, restart-while-
silenced reconciliation (no double-bump, live raise still +1), 90-day and
10,000-row archive prune, REST dispatch statuses (200/400/404), the real UDS
wire + canonical envelope, `X-Edge-Actor` end-to-end, body-only actor spoof
rejection, invalid-header `local` fallback, and zero control-write policy
calls. `test_iems_dido_alarm` adds the observer edge cases and the
initial-reconcile flag. `go test -race ./cmd/edge-webd` covers login/me
permissions for admin/operator/viewer, actor forwarding on the UDS header, and
session-username override of a spoofed inbound `X-Edge-Actor`.
