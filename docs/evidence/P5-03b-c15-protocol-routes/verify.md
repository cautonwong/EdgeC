# P5-03b c15 protocol route guard verify

Unit goal: make the hand-written protocol point tables answerable, then turn
"every metadata tag is routed or explicitly local-only" into a ctest. A new
sampling point that skips the protocol table must fail in CI instead of
falling through to a driver request with no route and the `idx = tag_id`
runtime fallback. This is a guard slice: the four tables, routes, poll tasks,
`native_id`, scalers, config loader, app and point model are unchanged.

Baseline `integration-night-2026-11-27` tip `98da2bdc`. Worktree
`/tmp/iems-p5-03b-c15-protocol-routes/wt`, branch
`worktree-P5-03b-c15-protocol-routes`. Not pushed, not merged,
`/tmp/iems-integration/wt`, `/home/edge/EdgeC` and
`/home/edge/test-platform` untouched.

## Commits

- Red `6deaa9e45955318732b0881331dcd4d6b67e0e73`: public accessor
  declarations with stub bodies (count 0, get -1), the full test file with a
  constant-OK `routes_check`, and the CMake registration. The build is green;
  1 of 11 cases passes (the positive synthetic table) and 10 fail. The four
  unused-function warnings in the red build come from the checker helpers the
  stub does not call.
- Green `e911064413e054f87d9ca00fd8d010b3d2e54037`: read-only accessors over
  the four static tables and the fixed-order checker. Build 0 warnings, 11/11
  cases pass.
- Evidence: this file.

## Changed files

- `cmd/iems/iems_driver_adapter.h` (+6): `iems_get_protocol_tag_count()` and
  `iems_get_protocol_tag()` contracts.
- `cmd/iems/iems_driver_adapter.c` (+41): one Modbus-family helper and the two
  accessors. Both only read `s_modbus_points`, `s_iec104_points`,
  `s_can_points`, `s_dlt645_points`; no table, route, poll or translation
  function changes.
- `tests/CMakeLists.txt` (+3): `add_edge_test(test_iems_protocol_routes ...)`.
- `tests/test_iems_protocol_routes.c` (new, 388 lines): `route_error_t`,
  `route_t`, `local_only_t`, the pure `routes_check()`, the real-table case,
  the accessor contract case, and 9 synthetic cases.

## Data shape

The accessors take the canonical protocol name that
`iems_driver_protocol_canonical()` outputs. `ModbusRTU`, `ModbusRTUHiCRC` and
`ModbusTCP` share `s_modbus_points`; `IEC104`, `CAN` and `DLT645` map to their
own tables. Unknown names and `NULL` return count 0. `iems_get_protocol_tag()`
returns 0 and writes `*tag_id` only for a valid index; out-of-range index,
unknown protocol, `NULL` protocol and `NULL` out all return -1 without
writing. Index bounds are per table, not global.

`routes_check()` reads only its arguments and returns the first violation in
the ticket order:

1. Per metadata row: id non-zero, name non-empty, id unique.
2. Per metadata row: a local-only tag must have no route (`STALE_LOCAL`);
   every other tag needs at least one route (`UNROUTED`).
3. Per route row: the tag must have metadata (`MISSING_META`), must not be
   local-only (`STALE_LOCAL`), and `(protocol, tag)` must be unique (`DUP`).
4. Per local-only row: the tag must have metadata (`LOCAL_UNKNOWN`), the tag
   must be unique (`LOCAL_DUP`), and the reason must be non-empty.

The local-only table is test specification, not production data: 2001/2002
(local ADC), 8005 (control write, not a poll), 9001-9005 (local HEALTH).

## Commands and raw output

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_protocol_routes -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_protocol_routes' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_protocol_routes
```

Configure rc 0 (`/tmp/p5-03b-c15-protocol-routes-verify/configure.log`).
Red build rc 0 with the four stub-helper warnings (`red-build.log`); red ctest
rc 8 (`red-ctest.log`):

```
protocol routes metadata tag 1003 has no route: want UNROUTED, got OK (repeat OK)
protocol routes route tag 1999 has no metadata: want MISSING_META, got OK (repeat OK)
protocol routes duplicate (ModbusRTU, 1003): want DUP, got OK (repeat OK)
protocol routes local-only tag 1003 also has a route: want STALE_LOCAL, got OK (repeat OK)
protocol routes local-only tag 1999 has no metadata: want LOCAL_UNKNOWN, got OK (repeat OK)
protocol routes local-only tag 1001 twice: want LOCAL_DUP, got OK (repeat OK)
protocol routes metadata id 0: want META_BAD, got OK (repeat OK)
protocol routes local-only tag 1001 with empty reason: want META_BAD, got OK (repeat OK)
[==========] tests: 11 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 10 test(s), listed below:
[  FAILED  ] test_real_protocol_routes
[  FAILED  ] test_accessor_contract
[  FAILED  ] test_unrouted_tag
[  FAILED  ] test_route_without_metadata
[  FAILED  ] test_duplicate_route
[  FAILED  ] test_route_on_local_only_tag
[  FAILED  ] test_local_only_without_metadata
[  FAILED  ] test_duplicate_local_only
[  FAILED  ] test_bad_metadata
[  FAILED  ] test_local_only_empty_reason
```

Green build rc 0, 0 warnings (`green-build.log`); green ctest rc 0
(`green-ctest.log`), binary rc 0 (`green-binary.log`):

```
[==========] tests: Running 11 test(s).
[ RUN      ] test_real_protocol_routes
11 routed / 8 local-only / 19 metadata
protocol rows: Modbus 8 / IEC104 4 / CAN 2 / DLT645 4
local-only 2001: local ADC ring sample, no field device
local-only 2002: RMS derived locally from the ADC ring
local-only 8005: control write, not a polled measurement
local-only 9001: local HEALTH flag, no device slot
local-only 9002: local HEALTH flag, no device slot
local-only 9003: local HEALTH flag, no device slot
local-only 9004: local HEALTH flag, no device slot
local-only 9005: local HEALTH flag, no device slot
[       OK ] test_real_protocol_routes
...
[==========] tests: 11 test(s) run.
[  PASSED  ] 11 test(s).
```

## A1 real table

`iems_get_tag_metadata()` returns 19 rows. The accessor-built route set has 18
rows over 11 distinct tags: Modbus 8, IEC104 4, CAN 2, DLT645 4. The 8
remaining metadata tags are the local-only set above. `routes_check()` returns
`ROUTE_OK`, and the test asserts 19 metadata / 11 routed / 8 local-only, 18
route rows, and the 8/4/2/4 per-protocol counts independently of the checker.

The CAN table holds 4001 `BATTERY_SOC` and 4002 `BATTERY_CURRENT`. 4001 is
also routed by Modbus, so 4002 is the only CAN-only tag; the ticket background
saying "4001/4002 only in CAN" is one row wide, the guard uses the tables as
they are.

## A2-A8 negative cases

Each synthetic table carries one fault only, so the expected code is the
first violation under the fixed order. "Red" is the same case at `6deaa9e4`
against the constant-OK checker; "green" is at `e9110644`.

| Case | Fault in the synthetic table | Expected | Red evidence | Green |
| --- | --- | --- | --- | --- |
| A1 | real four-table route set | OK | fails earlier: stub accessors return 0 rows | `test_real_protocol_routes` OK |
| A2 | metadata 1003 has no route and is not local | UNROUTED | `want UNROUTED, got OK` | `test_unrouted_tag` OK |
| A3 | route tag 1999 has no metadata | MISSING_META | `want MISSING_META, got OK` | `test_route_without_metadata` OK |
| A4 | two `(ModbusRTU, 1003)` rows | DUP | `want DUP, got OK` | `test_duplicate_route` OK |
| A5 | local 1003 also has a route | STALE_LOCAL | `want STALE_LOCAL, got OK` | `test_route_on_local_only_tag` OK |
| A6 | local 1999 has no metadata | LOCAL_UNKNOWN | `want LOCAL_UNKNOWN, got OK` | `test_local_only_without_metadata` OK |
| A6b | local 1001 listed twice | LOCAL_DUP | `want LOCAL_DUP, got OK` | `test_duplicate_local_only` OK |
| A7 | metadata id 0; name ""; name NULL | META_BAD | `want META_BAD, got OK` each | `test_bad_metadata` OK |
| A7c | duplicate metadata id 1001 | DUP_META | `want META_BAD, got OK` at the red SHA; split after comment review | `test_bad_metadata` OK |
| A7b | local 1001 reason "" | LOCAL_BAD | `want META_BAD, got OK` at the red SHA; split after comment review | `test_local_only_empty_reason` OK |
| A8 | accessor contract: unknown/NULL name, NULL out, per-table index bounds, Modbus three names agree | 0/-1 and no write | stub returns 0/-1 for every name, so the Modbus count and tag equality checks fail | `test_accessor_contract` OK |
| pos | one route each, same tag routed by Modbus and DLT645, one local-only tag | OK | passes on the stub, as designed | `test_synthetic_ok` OK |

The original red state reused `ROUTE_META_BAD` for a duplicate metadata id and
an empty local-only reason because the ticket enum had no dedicated codes. The
2026-11-29 comment review split them into `ROUTE_DUP_META` and
`ROUTE_LOCAL_BAD`; the red log above predates the split.

## A9 mutations

Each mutation is applied to the green test file, the target is rebuilt, the
binary runs, then the file is restored with `git checkout` and rebuilt green.
Logs are `/tmp/p5-03b-c15-protocol-routes-verify/mutation-<id>.log`; the
runner is `/tmp/p5-03b-c15-protocol-routes-verify/mutate.py`.

| Id | Mutation | Result | Failing case |
| --- | --- | --- | --- |
| a | UNROUTED branch removed from the metadata coverage loop | binary rc 1, 1/11 failed | `test_unrouted_tag`, `want UNROUTED, got OK` |
| b | MISSING_META branch removed from the route loop | binary rc 1, 1/11 failed | `test_route_without_metadata`, `want MISSING_META, got OK` |
| c | both STALE_LOCAL branches removed | binary rc 1, 1/11 failed | `test_route_on_local_only_tag`, `want STALE_LOCAL, got OK` |
| d | CAN table left out of the real route build | binary rc 1, 1/11 failed | `test_real_protocol_routes`, `real protocol routes: UNROUTED` (4002) |

Mutation d works because the real case asserts the checker result before the
count constants: a forgotten protocol table reports the semantic violation,
not just a count mismatch. All four restores rebuilt and ran green
(`mutation-<id>-restore.log`, 11/11).

## Guard results

All six ticket guards plus the SRP check are rc 0 on the green tree
(`/tmp/p5-03b-c15-protocol-routes-verify/guard-<name>.log`). No baseline or
debt entry was added or changed.

| Guard | rc | Last line |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_single_responsibility.py | 0 | All files and functions respect Single Responsibility bounds. |

## Residual risks

- YDT1363 has no static point table, so the guard cannot cover it. The
  accessor returns 0 for the canonical name `YDT1363`; when a table is added,
  the accessor and the guard must learn it in the same change.
- Runtime dynamic routes and the northbound IEC104 control space
  (`s_iec104_controls`, currently a sentinel row) are out of scope. The guard
  covers the four southbound poll tables only.
- The accessors accept canonical names only. Aliases such as `MODBUS` or
  `ydt1363_2014` must pass through `iems_driver_protocol_canonical()` first;
  the header states this.
- The 19/11/8 and 8/4/2/4 counts are deliberate constants. Adding a tag or a
  route row requires updating this test in the same commit, which is the
  intended failure mode.
- The local-only reasons are test specification, not production data. A
  future consumer that needs them at runtime must move them out of the test.
- The red log above predates the comment-review split of duplicate metadata id
  and empty local-only reason into `ROUTE_DUP_META` and `ROUTE_LOCAL_BAD`.
