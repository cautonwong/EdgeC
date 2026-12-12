# IEMS-G4 alarm management surface — proposal implementation

- Date: 2026-12-12
- Worktree: `/home/power/worktrees/iems-alarm-mgmt`
- Branch: `fix/alarm-mgmt-surface`
- Base: `ca8e3c8a`
- Status: **implemented per the proposed contract; operator ratification
  pending.** This is not a ratified API and does not claim the G4 gate passed;
  the alarm-management item in `gate.md` §4 stays `BLOCKED` and `Verified` is
  not used.

## Contract implemented

`docs/evidence/IEMS-G4/gate.md` §4 item 4 (five columns), with the three
parameters chosen by the decision table:

1. **SQLite persistence** — a dedicated `iems-alarm.db` file beside the product
   database (`iems.db`), opened by `iems_alarm_management.c`.
2. **Monotonic uint64 row id** — SQLite `INTEGER PRIMARY KEY AUTOINCREMENT`,
   rendered as a decimal string in JSON. It never reuses an id across restarts.
3. **Local UDS REST** — the existing HTTP/1.1-over-AF_UNIX management channel
   (`rest_uds_server.c`, peercred allowed-uids, mode 0600 socket), plus the
   `edge-webd` proxy because the existing proxy pattern was directly reusable.

## Behaviour

- Identity is `(source, code)`; at most one current row exists per pair.
- `raise`: inserts the current row or updates `lastAt`. `count` increments only
  when the row is inside an open silence window, so a repeated poll cannot
  inflate it. The evaluator reports the first evaluation and then condition
  edges only (see below).
- `ack`: applies only to an active unacked row; sets `acked`, `ackBy`, `ackAt`.
  A second ack is a 200 no-op. Ack on a silenced or cleared row is a no-op.
- `silence` (`durationMinutes`): sets `silencedUntil = now + duration`; the row
  stays visible with `state=silenced`; a same-code raise inside the window
  increments `count` and adds no row. `unsilence` clears the window and
  restores `acked`/`active`.
- `recover`: keeps the row as history (`active=0`); current query stops
  returning it, archive returns `state=cleared`.
- The evaluator gained an optional observer: first evaluation is always
  reported (a restarted store reconciles stale rows), then false->true raises
  and true->false recovers. The observer is wired only when the store opened.
- Alarm mutations never call a measurement or control path; the slice touches
  only its own SQLite file. `control_write_denial` is not consulted.

## Routes (as proposed)

| Method / path | Result |
| --- | --- |
| `GET /api/v1/alarms?limit=N` | `{items:[...]}` newest-first; default 50, max 1000 |
| `POST /api/v1/alarms/{id}/ack` | updated item |
| `POST /api/v1/alarms/{id}/silence` `{"durationMinutes":N}` | updated item |
| `POST /api/v1/alarms/{id}/unsilence` | updated item |
| `GET /api/v1/alarms/archive?limit=N` | `{items:[...]}` recovered rows |

Item fields: `id, ts, level, source, code, message, state, count, lastAt,
silencedUntil, ackBy, ackAt`. Times are ISO-8601 UTC strings. Error envelopes
carry `code`/`message`: unknown id 404, bad duration 400, store unavailable
503; `edge-webd` answers 403 (existing role gate) before the product socket
when the session role may not write alarms. `edge-webd` forwards the same
paths and bodies unchanged.

## Files

- `targets/iems/app/iems_alarm_management.{h,c}` — SQLite store and state
  machine.
- `targets/iems/app/iems_control_points.c` — JSON management adapter.
- `infra/uds_rpc/src/rest_server.c` — route parsing and status mapping.
- `components/edge_io/include/rest_control_port.h` — consumer-defined port.
- `targets/iems/app/iems_alarm_evaluator.{h,c}` — occurrence observer.
- `targets/iems/app/iems_app.c`, `iems_app_internal.h`,
  `iems_app_lifecycle.c`, `iems_app_manager_adapter.{h,c}` — composition,
  observer wiring, store lifetime.
- `go/cmd/edge-webd/{server.go,udsclient.go,server_test.go}` — proxy.
- `tests/test_iems_alarm_management.c`, `tests/test_iems_dido_alarm.c`,
  `tests/suites/iems.cmake` — tests.

## Decisions and ISSUES (spec gaps recorded, not silently fixed)

1. **`source`/`message`/`level` origins.** The proposal names the fields but
   not where they come from. The implementation reads `entityTypeDisplay` for
   `source`, `alarmInfo` for `message` and `severityDisplay` for `level`, and
   maps 严重/Critical→`critical`, 重要/Major→`major`, 一般/Minor→`minor`,
   警告/Warning→`warning`, 提示/Info/empty/unknown→`info`. The mapping and the
   field origins need ratification; an alarm definition missing those strings
   whose source/message exceed the store caps is rejected (logged), not
   truncated.
2. **Actor identity and permissions.** The UDS plane has no actor propagation
   and the REST server only knows peercred, so `ackBy` is the literal `local`.
   The C plane cannot produce the proposed 403; it accepts any allowed peer
   uid. The proxy uses the existing role gate: admin and operator may POST
   alarm actions, viewer gets `403 PERMISSION_DENIED` (covered by the Go test).
   There is still no per-session `core.alarm:write` permission (session
   permissions are empty), so the web UI's `canAck` stays false until the
   permission model is ratified. `ackBy` and the permission mapping are open
   decisions.
3. **Silence window after recover.** The proposal says silence applies to a
   `(source, code)` for the duration; the implementation lets an unexpired
   window cover a new row for the same pair after the old row was recovered.
   `unsilence` clears it. The prose does not state this case.
4. **`count` semantics.** It counts raises while a silence window is open (and
   is 1 for a fresh row). A raise on an already-active non-silenced row updates
   `lastAt` but not `count`; this also avoids inflating the count on restart.
   The first evaluation after a restart is still reported as a raise, so a
   restart while a row is silenced adds one to `count`; the text does not cover
   that case.
5. **Defaults not in the text.** Query default limit 50 / max 1000, archive
   order by id descending, and ISO-8601 UTC timestamps are implementation
   choices.
6. **Non-goals unchanged:** WebSocket alarm push, CSV archive export (the JSON
   archive query is implemented because it is in the observable-output column),
   real `alarm_def` rule content, control actions and MCP alarm tools are not
   implemented.
7. **Storage placement.** The dedicated `iems-alarm.db` keeps alarm acks out of
   the product schema; product backup/restore does not include it yet. That is
   an open decision, not silently folded into the main database.
8. **Retention.** The proposal defines no archive purge or retention policy, so
   recovered rows accumulate in `iems-alarm.db` indefinitely.

## Verification

Focused Debug `iems` build and tests (details in the gate evidence):

```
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
test binaries passed (59 cases) under `flock`; SRP, composition-root budget,
doc-reference and build-warning guards exit 0.

Covered by `test_iems_alarm_management`: raise/ack/silence/unsilence/recover,
idempotent ack, invalid duration, unknown/archived ids, count growth inside a
silence window, restart persistence with a monotonic id, REST dispatch statuses
(200/400/404), the real UDS wire + canonical envelope, and zero control-write
policy calls. `test_iems_dido_alarm` adds the evaluator observer edge cases.
`go test ./cmd/edge-webd` passed, including the alarm proxy forwarding and the
role-gate 403 for a viewer.
