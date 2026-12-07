# IEMS-ARCH-D52 MQTT downlink identity and command idempotency

Goal: the IEMS MQTT downlink stops accepting anonymous `{p,v}` writes. A frame
must carry an application-layer token and a command ID; a missing or wrong
token is rejected without submitting, and the same command ID is submitted at
most once inside a 60 s TTL.

Baseline `2753d7e8`. Worktree `/tmp/iems-arch-d52/wt`, branch
`worktree-IEMS-ARCH-D52`. Debt register `docs/architecture/00-debt-register.md`
D-52; acceptance predicate "无凭证写请求被拒；重复命令只执行一次".
Not pushed, not merged.

Commits:

- Red: `e187fda2` (tests only: the new contract does not compile against the
  old code)
- Green: `3e8c0a32` (`mqtt_json_codec`, `driver_mqtt_json`,
  `iems_north_adapter`; focused suite green)
- Fix (coordinator review): the commit carrying this section: token env read
  moved from `cmd/iems/iems_app.c` to `cmd/iems/iems_app_lifecycle.c` to
  restore the composition-root line budget, and the pty test run added
- Evidence: this file

## Design note (written before the implementation)

The ticket's design forks are adopted as specified; no fork below needed a new
product or security call.

| decision | choice | why |
| --- | --- | --- |
| frame shape | `{"p":"<point>","v":<number>,"id":"<cmd-id>","token":"<token>"}` | ticket suggestion; `id`/`token` are required non-empty JSON strings, at most 63 bytes each, extra scalar keys keep the old leniency |
| parser owner | new strict entry `mqtt_json_decode_downlink_cmd` in `mqtt_json_codec.h` plus `mqtt_downlink_cmd_t` | format knowledge stays with the codec (ADR-0011 N6-2); the old `mqtt_json_decode_downlink` stays for SmartBox/DCU read paths |
| token source | environment `IEMS_NORTH_DOWNLINK_TOKEN`, read once in `iems_app_start` (`cmd/iems/iems_app_lifecycle.c:94`) before `iems_app_run` starts northbound, into `iems_north_ctx_t.downlink_token` | composition-root rule: new wiring belongs in lifecycle/settings, not the root file; `cmd/iems/iems_app.c` is a line-budget ledger and stays at 601. Tests set the ctx field directly, so no `getenv` in the adapter |
| fail closed | `downlink_token == NULL` or `""` rejects every frame with `ack.0=0` | ticket; an unconfigured deployment loses downlink writes instead of accepting anonymous ones |
| token compare | length + byte XOR accumulation in `_token_equal` | no early return on the first different byte, so timing does not reveal a matching prefix; length is necessarily visible |
| idempotency cache | fixed 64 slots inside `iems_north_ctx_t`, no global, no allocation | ticket; per-instance state also keeps tests isolated |
| TTL / eviction | 60 s on `CLOCK_MONOTONIC`; a full cache evicts the slot with the earliest expiry (oldest), empty slots have expiry 0 | ticket; min-expiry is oldest because the clock is monotonic |
| dedupe point | after parse, token, name resolve and route, before `submit_control` | the cache only holds commands that passed every deterministic gate |
| duplicate frame | no submit; replay the first submission's accepted bool in `<name>.ack`; `downlink_duplicates++`; return 0 | ticket says duplicates only ack; replaying the stored bool avoids claiming success when the first submit failed |
| failed submit | the id stays cached with accepted=false, so a same-id retry is not submitted again | the invariant is at-most-once `submit_control` per id, not at-least-once; the master retries with a new id |
| counters | `downlink_rejected` on every path that acks 0 (parse/token/name/route/submit), `downlink_duplicates` on dedupe | ticket's "拒绝与重复都计数" with one observable counter per class |
| threading | no lock; the cache is touched only by the downlink callback, and one Paho client serializes `_on_message` on its callback thread (`adapters/mqtt_transport/src/mqtt_producer.c:110-121`); `downlink_token` is immutable after init | adding a mutex to a zero-initialized ctx would need an init path; the result pool keeps its own lock because bus/IO completion callbacks are genuinely concurrent, the cache is not |
| backward compatibility | IEMS MQTT downlink only: legacy `{p,v}` frames are now rejected. SmartBox (`cmd/smart_box/smartbox_north_adapter.c`) and DCU (`cmd/dcu/dcu_north_source.c`) keep the old decoder and old frames. An IEMS deployment must set `IEMS_NORTH_DOWNLINK_TOKEN` before downlink writes work | ticket; migration impact is a configuration prerequisite and a fail-closed period until the variable is set |

Preserved: the 8005 auto-source gate still belongs to the c20 sink
(`iems_node_apply_pcs_command`); this diff does not edit that path, and the
adapter still submits through the injected `submit_control` port. Not in
scope: broker TLS/accounts, signing/encryption, 8005 semantics, manual mode.

## Independent expectation derivation

Expected values below come from the ticket's five-column spec plus the existing
documented ack contract in `iems_north_adapter.h` (bad frame -> `ack.0=0`;
accepted ack is `<name>.ack=<submit_control rc == 0>`), not from the new code.

- Missing or wrong token, and legacy `{p,v}`: rejection happens before name
  resolution, so tag is 0 and name is NULL. The wire ack must be exactly
  `ack.0=0`; `submit_calls` must stay 0; `downlink_rejected` becomes 1.
- Unconfigured token (`NULL` then `""`): fail-closed, so both otherwise valid
  frames reject: 0 submits, rejected counter reaches 2, two `ack.0=0` frames.
- Same id twice: first frame submits (`submit_calls == 1`) and acks
  `BATTERY_SOC.ack=1`; the duplicate must not submit and must ack the same
  `<name>.ack=1`; `downlink_duplicates` becomes 1. Two acks, one submit.
- Different ids: both submit; no duplicate counter; two acks.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| frame carries `{p,v,id,token}`; missing/empty id or token is a format error | `mqtt_json_decode_downlink_cmd` + `_decode_downlink` (`driver_mqtt_json.c:233-319`), contract at `mqtt_json_codec.h:44-65` |
| invalid or missing token rejects with no submit | token gate at `iems_north_adapter.c:181-188`; constant-time compare at `:125-137`; config read at `iems_app_lifecycle.c:94` |
| same command ID at most once within TTL | fixed slots at `iems_north_adapter.h:64-92`; `_cmd_slot` at `iems_north_adapter.c:146-167`; duplicate branch at `:209-217` |
| rejected and duplicate both counted | `downlink_rejected++` on every ack-0 path (`:177,184,192,202,231`), `downlink_duplicates++` at `:211` |
| legacy `{p,v}` defaults to reject | strict parser requires both `got_id`/`got_token`; old `{p,v}` fails at `driver_mqtt_json.c:299-303` |
| 8005 auto source gate not bypassed | no edit to `iems_node_apply_pcs_command` / c20 sink; adapter still calls the injected `submit_control` port only |
| observable output: parse result, submits, accepted/result acks, reject/duplicate counters | logs at `iems_north_adapter.c:178,185,213`; counters asserted by the e2e suite; ack payloads asserted in the suite |

## Commands and raw output

Configure (CI-matching flags; `.github/workflows/ci.yml:74`):

```
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

Red (at `e187fda2`, tests only; `/tmp/iems-arch-d52/red-build.log`, build rc 1):

```
cmake --build build --target test_northbound_downlink test_northbound_downlink_e2e -j4
...
tests/test_northbound_downlink.c:90:5: error: unknown type name 'mqtt_downlink_cmd_t'
tests/test_northbound_downlink.c:92:22: error: implicit declaration of function 'mqtt_json_decode_downlink_cmd'
tests/test_northbound_downlink_e2e.c:218:14: error: 'iems_north_ctx_t' ... has no member named 'downlink_token'
tests/test_northbound_downlink_e2e.c:387:28: error: ... has no member named 'downlink_rejected'
tests/test_northbound_downlink_e2e.c:388:28: error: ... has no member named 'downlink_duplicates'
ninja: build stopped: subcommand failed.
```

Green (at `3e8c0a32`):

```
cmake --build build --target test_northbound_downlink test_northbound_downlink_e2e test_iems_modbus_rtu_uart_pty -j4
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^(test_northbound_downlink|test_northbound_downlink_e2e)$' --output-on-failure
```

`/tmp/iems-arch-d52/final-ctest.log` (ctest rc 0):

```
1/2 Test #250: test_northbound_downlink .........   Passed    0.51 sec
2/2 Test #251: test_northbound_downlink_e2e .....   Passed    9.18 sec

100% tests passed, 0 tests failed out of 2
```

Direct binaries, `/tmp/iems-arch-d52/green-northbound-downlink.raw.log` and
`green-northbound-downlink-e2e.raw.log` (both rc 0):

```
test_northbound_downlink:      [==========] tests: 7 test(s) run.  [  PASSED  ] 7 test(s).
test_northbound_downlink_e2e:  [==========] tests: 18 test(s) run. [  PASSED  ] 18 test(s).
```

Runtime evidence of the counters/acks in the e2e raw log:

```
[WARN][NB] IEMS downlink on 'spBv1.0/G/NCMD/N1': 不是 {p,v,id,token} 帧
[WARN][NB] IEMS downlink on 'spBv1.0/G/NCMD/N1': token 缺失或无效，拒绝
[INFO][NB] IEMS downlink on 'spBv1.0/G/NCMD/N1': 命令 id 'dup-1' 在 60 s 内重复，不再提交
```

The suite asserts the exact counters: `downlink_rejected` = 1 for bad frame,
unknown name, no route, submit failure, missing token, wrong token and legacy
frame; = 2 for the two unconfigured-token frames; `downlink_duplicates` = 1 for
the repeated id and 0 elsewhere. The duplicate case asserts one submit, two
`BATTERY_SOC.ack=1` publishes, and no second result.

Note: the red suite contained one over-pinned assertion (`drv.values` counts
ack encodings, not control submissions). It was corrected in the green commit
before the final run; the behavior assertions (submit count, ack payloads) are
unchanged.

## Fix after coordinator review: composition-root budget

The green commit added two lines to `cmd/iems/iems_app.c`, a shrink-only
composition-root ledger. The budget guard reported
`cmd/iems/iems_app.c|grew 601 -> 603` (rc 1). The token read moved to
`iems_app_start` in `cmd/iems/iems_app_lifecycle.c`, before `iems_app_run`
starts northbound; the comment moved with it. `cmd/iems/iems_app.c` is back at
601 lines and has no net diff against the base.

Before the fix, run on the green tree:

```
❌ [COMPOSITION_ROOT_BUDGET] violations:
   - cmd/iems/iems_app.c|grew 601 -> 603
rc=1
```

After (`/tmp/iems-arch-d52/budget-after.log`):

```
⚠️  [COMPOSITION_ROOT_BUDGET] roots shrank; run --update-baseline: cmd/dcu/dcu_north_adapter.c 205 -> 202
✅ [COMPOSITION_ROOT_BUDGET] clean. 16 root(s).
rc=0
```

The dcu shrink warning predates this ticket and is not a violation.

Rebuild and rerun after the move (`/tmp/iems-arch-d52/fix-build.log`,
`fix-ctest.log`, `fix-pty-ctest.log`):

```
cmake --build build --target test_northbound_downlink test_northbound_downlink_e2e test_iems_modbus_rtu_uart_pty -j4   (rc 0)

LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^(test_northbound_downlink|test_northbound_downlink_e2e)$' --output-on-failure
1/2 Test #250: test_northbound_downlink .........   Passed    0.51 sec
2/2 Test #251: test_northbound_downlink_e2e .....   Passed    9.15 sec
100% tests passed, 0 tests failed out of 2   (rc 0)

LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^test_iems_modbus_rtu_uart_pty$' --output-on-failure
1/1 Test #430: test_iems_modbus_rtu_uart_pty ....   Passed    2.06 sec
100% tests passed, 0 tests failed out of 1   (rc 0)
```

All three focused tests are green after the move. The adapter-side mutation
results below were measured before the move on the same adapter code; the move
only relocates where the env is read and does not touch those paths.

## Mutations

Every mutation was applied to `3e8c0a32`, rebuilt, run as the focused binary,
and reverted with `git checkout --`. Logs are
`/tmp/iems-arch-d52/mut-<id>.log`.

| id | mutation | expected red case | observed |
| --- | --- | --- | --- |
| M1 | delete token content comparison (only check configured) | wrong token, unconfigured | `test_wrong_token_rejects_without_submit` and `test_unconfigured_token_rejects_valid_frame` failed; binary rc 2 |
| M2 | treat unconfigured token as pass | unconfigured | `test_unconfigured_token_rejects_valid_frame` failed; rc 1 |
| M3 | delete same-id lookup in `_cmd_slot` | duplicate | `test_duplicate_id_submits_once_and_acks_each_time` failed at `2 != 1` (submit count); rc 1 |
| M4 | remove `return 0` so a duplicate falls through and submits | duplicate | same test failed at `2 != 1`; rc 1 |
| M5 | set `IEMS_NORTH_CMD_TTL_US` to 0 (cache never hits) | duplicate | same test failed at `2 != 1`; rc 1 |
| M6 | drop the parser's `got_id/got_token` requirement | strict parser | `test_decode_cmd_rejects_missing_identity` failed (`0 == 0` for the legacy frame); rc 1 |

The ticket also lists "bypass the 8005 source gate". That gate lives in the c20
sink (`iems_node_apply_pcs_command`), not in this diff; no changed line can
bypass it, so no mutation was applied. Its regression protection remains the
c20 suite (`test_iems_pcs_sink`), not run here per the focused-only boundary.

## Guards

Six guards relevant to the changed C files, plus the composition-root budget
guard, run on the final tree
(`/tmp/iems-arch-d52/guard-*.log`, `budget-after.log`):

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_composition_root_budget.py | 0 | clean. 16 root(s). (pre-existing dcu shrink warning) |

Commands: `python3 ci/scripts/<guard>.py --root .`.

## Residuals

- The focused pair and `test_iems_modbus_rtu_uart_pty` all ran and passed after
  the budget fix. No full ctest, no sanitizer run.
- The composition-root wiring itself (`iems_app_start` reading the env) has no
  direct unit test: the focused suites set `ctx.downlink_token` directly. The
  fail-closed default is covered at the adapter level (NULL and empty token)
  and the budget guard covers the line count, not the wiring behavior.
- The 60 s TTL is only exercised as a hit. Expiry and full-cache eviction (64
  unique ids then replay of the oldest) have no direct test; the bound is
  structural (fixed array, no allocation) and M5 shows the TTL axis is live.
  A full-cache replay test is the follow-up if eviction correctness matters.
- No lock protects the cache or counters. This relies on one serialized MQTT
  callback thread per instance (true for the single Paho client in
  `mqtt_producer.c`). A second transport or a direct concurrent caller of
  `on_downlink` would race. Documented in the header.
- The token is a bearer secret carried in the MQTT payload. Anyone who can
  read the topic, the process env, or the config can control points; TLS,
  signing and broker accounts are non-goals. Token rotation requires a
  restart because `iems_app_start` reads env once.
- Frame token/id longer than 63 bytes do not parse (fail closed). Token
  comparison leaks length by construction.
- A same-id retry after a failed submit is deliberately not resubmitted inside
  the TTL; the master must use a new id.
- 8005 auto semantics and the c20 source gate were not exercised here; no
  changed file touches them.
- Nothing was pushed or merged; no other worktree or test-platform was touched.

## Files changed

Production:

- `modules/edge_io/include/mqtt_json_codec.h` (strict command shape and parser
  declaration)
- `adapters/io_drivers/src/driver_mqtt_json.c` (shared parse body, strict entry)
- `cmd/iems/iems_north_adapter.h` (ctx token, fixed cache, counters, contract)
- `cmd/iems/iems_north_adapter.c` (token gate, constant-time compare, dedupe)
- `cmd/iems/iems_app_lifecycle.c` (read `IEMS_NORTH_DOWNLINK_TOKEN` in
  `iems_app_start`, before northbound starts)

`cmd/iems/iems_app.c` was touched by the green commit and restored by the fix
commit; it has no net diff against the base and stays at 601 lines.

Tests:

- `tests/test_northbound_downlink.c` (strict codec cases)
- `tests/test_northbound_downlink_e2e.c` (token/dedupe/legacy cases, updated
  result cases)
- `tests/test_iems_modbus_rtu_uart_pty.c` (adopt the new frame contract; run
  green after the budget fix)
