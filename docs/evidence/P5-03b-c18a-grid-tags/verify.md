# P5-03b c18a grid q/s tag verify

Unit goal: give the IEMS tag catalog the two grid q/s measurement points that
v3 already exposes in `config/tag_addr_map.json`, without touching the samples
module or the c10 observe beat. Tags 1005 GRID_REACTIVE_POWER (kvar) and 1006
GRID_APPARENT_POWER (kVA) must exist in the header constants, metadata, point
model, Modbus point table and poll route, and the c12/c15 guards must be green
at the new counts. The device/slave and register provenance are recorded
below; 1003's profile misalignment is left to the migration that owns it.

Baseline `2506fcdd`. Worktree `/tmp/iems-p5-03b-c18a-grid-tags/wt`, branch
`worktree-P5-03b-c18a-grid-tags`. Not pushed, not merged.
`/tmp/iems-integration/wt`, `/home/edge/EdgeC` and
`/home/edge/test-platform` untouched. The samples module and
`iems_app_observe` are unchanged, so every samples assertion is unchanged.

## Commits

- Red `34212993`: the five focused tests expect 21 metadata / 16 mapped /
  13 routed / 20 route rows / 12 poll tasks, the 30315/30319 Modbus rows with
  scaler 0.1, and the bus 0 slave 1 poll route. Production tables are
  unchanged, so the tests fail. The build is green at red.
- Green `e7c5e3a1`: the two header constants, two metadata rows, two point
  model rows, two Modbus rows, two poll intervals, the point-model header
  count, and the retuned loader count. All focused tests pass.
- Evidence: this file (single follow-up commit).

## Changed files

Production, 18 lines added and 2 comment lines changed:

- `cmd/iems/iems_driver_adapter.h` (+2): `IEMS_TAG_GRID_REACTIVE_POWER 1005`,
  `IEMS_TAG_GRID_APPARENT_POWER 1006`.
- `cmd/iems/iems_driver_adapter.c` (+10): two `s_modbus_points` rows, two
  `s_iems_tag_polls` rows, two `s_iems_tag_metadata` rows.
- `cmd/iems/points/iems_point_model.c` (+2): dense 14/15 entries.
- `cmd/iems/points/iems_point_model.h` (comment only): mapped short-name count
  14 to 16.

Tests, 80 lines added and 16 changed:

- `tests/test_iems_tag_catalog.c`: counts 19/14 to 21/16; new
  `test_new_grid_q_s_tags` pins metadata fields, point model, Modbus row and
  poll interval for both tags.
- `tests/test_iems_protocol_routes.c`: 21 metadata, 10 Modbus rows, 20 route
  rows, 13 routed, and the accessor Modbus count 10.
- `tests/test_iems_config_loader.c`: golden point count 8 to 10, poll tasks
  10 to 12 (three call sites plus the rollback case), 1005/1006 point rows
  and poll routes. The route asserts run before the count asserts.
- `tests/test_iems_point_model.c`: 1005 slot 14 and 1006 slot 15 in the
  known-name table.
- `tests/test_iems_tag_map.c`: 1005/1006 in the mapped table; the unknown-tag
  fallback case moves from 1005 to 1007.

`git diff --stat 2506fcdd..e7c5e3a1`: 9 files changed, 98 insertions, 18
deletions.

## Register and scale evidence

v3 site truth, `/home/edge/iems_v3/config/tag_addr_map.json`:

| v3 point | v3 line | function | address | type | order | coefficient | EdgeC row |
| --- | --- | --- | --- | --- | --- | --- | --- |
| GRID_METER.ActivePower (1003 today) | 162 | 4 | 30311 | int | AB | 10 | key 12, unchanged, see residuals |
| GRID_METER.ReactivePower | 166 | 4 | 30315 | int | AB | 10 | key 30315, dense 14, scaler 0.1, length 1 |
| GRID_METER.ApparentPower | 170 | 4 | 30319 | int | AB | 10 | key 30319, dense 15, scaler 0.1, length 1 |
| GRID_METER.PowerFactor | 174 | 4 | 30323 | int | AB | 1000 | not added, c18b derives pf from p/s |

v3 divides by the coefficient to get the engineering value, so coefficient 10
means 0.1 kvar/kVA per raw count. EdgeC multiplies raw by `scaler`, so the two
rows carry `scaler = 0.1f`. `int` with order AB is one signed 16-bit register
in v3 (`src/modbus_tcp_ser.c:449` packs a `short`), so both rows carry
`length = 1`.

Device and slave. v3 `config/device_config.json:10` puts GRID_METER on
`RS485_1` with `addr 1`. The converted EdgeC fixture has METER_A on RS485_1
addr 1, which the converter maps to bus 0 and slave 1. The catalog attaches
the 1005/1006 rows to that device, and the poll loader writes bus 0 device 1
poll tasks for both. The config loader test asserts
`iems_poll_task_route(svc, 1005|1006) == 0` with bus 0, slave 1,
`ModbusRTUHiCRC`.

## Independent expected-value derivation

The tests do not read the values back from the new code. Derivation from the
v3 row alone:

- v3 `GRID_METER.ReactivePower` is an `int` with coefficient 10. A raw
  register value of 30 is 30 / 10 = 3 kvar in v3. EdgeC stores raw and
  multiplies by the row scaler, so 30 x 0.1 = 3.0 kvar. That is the A1 value
  in the c18 spec.
- v3 `GRID_METER.ApparentPower` is coefficient 10 as well, so raw 1044 is
  104.4 kVA, and the c18 A1 value 10.44 kVA corresponds to raw 104.4. The
  sample slice owns that conversion; this slice pins raw x 0.1 only.
- The metadata bounds follow the register width, not a site guess. A signed
  16-bit raw range is -32768..32767. With scaler 0.1 that is -3276.8..3276.7
  kvar. Apparent power is a magnitude, so 0..3276.7 kVA.
- The Modbus key is the v3 address literal. v3 `analysis_addr` parses the
  `"30315"` string as decimal 30315 with no 30001 offset
  (`/home/edge/iems_v3/src/common.c:362-374`). EdgeC
  `MODBUS_NATIVE(30315, 1)` carries the same decimal in the 16-bit address
  field. The north-server versus southbound-template caveat is in residuals.

## Commands and raw output

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_tag_catalog test_iems_protocol_routes test_iems_config_loader test_iems_point_model test_iems_tag_map -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_tag_catalog|test_iems_protocol_routes|test_iems_point_model|test_iems_tag_map|test_iems_config_loader$|test_iems_config_loader_linked' --output-on-failure
```

Configure rc 0 (`/tmp/c18a-configure.log`). Red build rc 0
(`/tmp/c18a-red-build.log`). Red ctest rc 8
(`/tmp/c18a-red-ctest-core.log`, `/tmp/c18a-red-ctest-loader.log`):

```
19 metadata / 14 mapped / 5 health / 8 unmapped legacy
[  FAILED  ] test_real_catalog
[  FAILED  ] test_new_grid_q_s_tags
protocol rows: Modbus 8 / IEC104 4 / CAN 2 / DLT645 4
[  FAILED  ] test_real_protocol_routes
[  FAILED  ] test_accessor_contract
[  FAILED  ] test_known_name_round_trip
[  FAILED  ] test_short_names_share_dense_with_point_model
[  ERROR   ] --- 8 != 10   (test_iems_config_loader.c:253)
[  ERROR   ] --- 10 != 12  (test_iems_config_loader.c:374)
[  ERROR   ] --- 10 != 12  (test_iems_config_loader.c:432)
```

Green build rc 0, 0 warnings (`/tmp/c18a-green-build.log`,
`/tmp/c18a-green-build3.log`). Final focused ctest rc 0
(`/tmp/c18a-final-ctest.log`):

```
1/6 test_iems_config_loader ..........   Passed
2/6 test_iems_config_loader_linked ...   Passed
3/6 test_iems_point_model ............   Passed
4/6 test_iems_tag_catalog ............   Passed
5/6 test_iems_protocol_routes ........   Passed
6/6 test_iems_tag_map ................   Passed
100% tests passed, 0 tests failed out of 6
```

Guard counts, binaries run directly:

```
21 metadata / 16 mapped / 5 health / 8 unmapped legacy
[==========] test_iems_tag_catalog: 14 test(s) run, 14 passed
13 routed / 8 local-only / 21 metadata
protocol rows: Modbus 10 / IEC104 4 / CAN 2 / DLT645 4
[==========] test_iems_protocol_routes: 11 test(s) run, 11 passed
[==========] test_iems_config_loader: 35 test(s) run, 35 passed
```

The local-only set is still the same 8 tags, 2001/2002/8005/9001-9005.
The metadata is 21, the mapped point rows 16 at dense 0..15, the health rows
5 at dense NONE, the legacy unmapped rows 8.

## Mutation table

Each mutation is applied to the green tree, the targets rebuild, the tests
run, then the file is restored with `git checkout` and rebuilt green. Runner
`/tmp/c18a-mutations/run_mutations.py`, logs
`/tmp/c18a-mutations/mutation-<id>-*.log`.

| Id | Mutation | Observed red | Failing case |
| --- | --- | --- | --- |
| a | remove the 1005 `key = 30315` row from `s_modbus_points` | ctest rc 8; `real protocol routes: UNROUTED`; catalog new case `(nil) == (nil)` at `test_iems_tag_catalog.c:254` | `test_real_protocol_routes`, `test_new_grid_q_s_tags` |
| b | point model 1006 dense 15 to 14 | ctest rc 8; `real tag catalog: DUP_DENSE`; point model `14 != 15` | `test_real_catalog`, `test_known_name_round_trip` |
| c | skip 1005 in `iems_config_catalog_static` | ctest rc 8; `-1 != 0` at the 1005 poll-route assert (`test_iems_config_loader.c:369`), plus count `11 != 12` | `test_apply_sqlite_and_routes`, `test_golden_families_load` |

All three restores rebuilt rc 0 and ran rc 0. The worktree is clean after
the run.

## Guard results

All six ticket guards plus the SRP check are rc 0 on the green tree
(`/tmp/c18a-guards/<name>-final.log`). No baseline or debt entry was added.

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

- 1003 profile alignment is open and deliberately not changed.
  `cmd/iems/iems_driver_adapter.c:113` polls Modbus key 12 with length 2 and
  scaler 1.0, while v3 `GRID_METER.ActivePower` is address 30311
  (`/home/edge/iems_v3/config/tag_addr_map.json:162`). The c18 spec makes
  1003's W/sign a non-goal, and the task pool lists the 12 vs 30311 alignment
  as a separate config migration. The metadata still says min 0
  (`cmd/iems/iems_driver_adapter.c:538`) although v3 serves P signed.
- v3 provenance caveat. `tag_addr_map.json` is documented as the v3 Modbus
  TCP server endpoint table, not the southbound meter template
  (`/home/edge/migration/tag-config-map.md`, section 4 item 18; the file is
  loaded by the TCP server at `/home/edge/iems_v3/src/modbus_tcp_ser.c:1015`).
  The southbound template `METER_96j_MODBUS.json`, named by
  `/home/edge/iems_v3/config/device_config.json:10`, is absent from the v3
  repo. The two new rows use the v3 addresses because the c18 spec and the
  task pool name them as the site truth. If the field meter's holding-register
  template differs, those rows move with the template and not with this file.
- Function code mismatch. The v3 rows use function code 4, input registers.
  EdgeC encodes FC3 for every poll (`adapters/io_drivers/src/modbus_rtu_driver.c:85`,
  `adapters/io_drivers/src/modbus_tcp_driver.c:100`), and `modbus_map_t` has
  no per-point function code. If the grid meter serves q/s only as input
  registers, c18b cannot read them without a per-point FC design. That is a
  device-profile product decision, not a register this slice may invent.
- Signed q decode gap, blocks c18b A2. EdgeC decodes a one-register read as
  unsigned u16 (`adapters/io_drivers/src/modbus_rtu_driver.c:174`,
  `adapters/io_drivers/src/modbus_tcp_driver.c:182`). v3's int/AB is a signed
  short (`/home/edge/iems_v3/src/modbus_tcp_ser.c:449-451`). A negative raw q
  becomes 3276.8..6553.5 instead of -0.1..-3276.8, so `grid_pf = p/s` in
  c18b cannot satisfy A2 with the current Modbus read path. The signed decode
  needs its own design (per-point signedness) before c18b's A2 can pass.
- Metadata bounds are the register bound, not a site engineering range. v3
  defines no range. q is -3276.8..3276.7 kvar and s is 0..3276.7 kVA. If a
  site range arrives, update the two rows.
- The static catalog is per protocol, not per device profile. Every
  provisioned Modbus meter receives 1005/1006. Today only GRID_METER is
  provisioned (RS485_1 to bus 0), so the route is unique. A second
  provisioned Modbus meter would make `iems_poll_task_route` return -2 for
  these tags and needs a per-device point profile.
- Not run in this slice, by instruction: full ctest, arch gates and
  fanalyzer. The main thread runs the battery after merge.
