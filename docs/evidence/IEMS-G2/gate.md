# IEMS-G2 PCS pilot: in-repo gate evidence

Date: 2026-12-11. Branch `feat/g2-pcs-pilot`, base commit `1f0d61f9`
(includes the DIDO runtime, C2A, TSan and P0 fixes). Local commits only.

This file covers the **in-repo half** of route G2. It does not claim the G2
gate: the real v3 double-run, real inputs and field hardware are BLOCKED, and
no line below is labelled `Verified`.

Labels used (route §4/§6, DEC-18):

- `Verified` — proven against the real v3 target or field hardware. **None.**
- `Tested (fixture)` — focused unit/CTest proof with spec-derived expectations.
- `Blocked` — the input/hardware needed to prove the line is absent.

## 1. Audit matrix (G2 work items)

| G2 work item | Status | File / test evidence | Gap |
| --- | --- | --- | --- |
| PCS adapter (feilton/xiankong) | Implemented, `Tested (fixture)` | `targets/iems/app/vendor/iems_vendor_pcs_a.c` (`feilton_ops`), `iems_vendor_pcs_b.c` (`xiankong_ops`), framework `iems_vendor_semantics.c`; `tests/test_iems_vendor_semantics.c` (32 cases); design audit `docs/design/pcs-vendor-capabilities.md` | Fake tag port only; register semantics, units, magic values UNCHECKED on hardware (§5 of that doc) → Blocked |
| Point table | Implemented for 10 PCS read points, `Tested (fixture)` | Single source `targets/iems/mappings/iems_modbus_mapping.yaml` (20 rows = 10 measurements + 10 slotless DIDO), generated header, `targets/iems/app/iems_driver_adapter.c` view; template-scoped DIDO selection (`iems_template_scope_*`) polls the wire block only for devices whose template `read_reg[].tag` names `DIDO_REG0..9`; guard `ci/scripts/check_iems_point_mapping.py` | v3 424 `dev.node` names and DEC-05 templates absent → DIDO gate proven with synthetic templates only; DIDO slots runtime-owned |
| Config (ems/lc/PF/EV/envelope) | Implemented, `Tested (fixture)` | `targets/iems/app/iems_pcs_settings.[ch]`; `tests/test_iems_pcs_settings.c` (17 cases); golden converted inputs under `tools/migration/golden/` | Real customer configs (DEC-05) absent → Blocked |
| Reactive power strategy | Closed loop `Tested (fixture)`; hardware Q `Blocked` | 13 PF test binaries / 167 cases: `iems_pf_decision`, `iems_pf_core`, `iems_pf_strategy`, `iems_pf_alloc`, `iems_pf_dispatch`, `iems_pf_safety*`, `iems_pf_gate`, `iems_pf_cycle`, `iems_pf_gain`, `iems_pf_command`, `iems_pf_fault`, `iems_pf_overshoot`; new `iems_samples_add_reactive` path (`tests/test_iems_strategy_samples.c` A8-A10), `tests/test_iems_app_observe.c` C2a reactive, `tests/test_iems_control_loop.c` Q path, `tests/test_iems_pcs_sink.c` A13-A15 | q_avail/PF units now derive from the injected PCS roster (kW -> kvar, v3 formula) and the station `pcs_q_kvar` reaches the sink/PCS controller; the app has no PCS producer yet and no Q tag/register exists, so live q_avail and hardware Q egress stay Blocked |
| Observed north | Partial, `Tested (fixture)` | Observe-only beat `iems_app_observe.[ch]` + timer in `iems_app_lifecycle.c:123-163`; `tests/test_iems_app_observe.c` (18 cases), sample boundary `tests/test_iems_strategy_samples.c` (8 cases) | Read path proven on fixtures; no v3 replay/parity → Blocked |
| old/shadow/new bench | Startup wiring implemented, `Tested (fixture)` | Shadow hard gate (`iems_node.c`, `iems_execution_adapter.c`, `iems_app.c`); state primitive `tests/test_iems_capability_state.c` (4 cases); startup `launch.json` loader + boot gate `iems_capability_launch.[ch]`, `tests/test_iems_capability_launch.c` (6 cases); `tests/test_iems_shadow_gate.c` (9 cases), `tests/test_iems_pcs_sink.c` A4 | `old`/`shadow`/`new` now come from `EDGE_CONFIG_DIR/launch.json` at boot and only `new` controls. No v3-authoritative `old` run, no automatic switch, no v3 target → Blocked |
| G2 traps | Implemented, `Tested (fixture)` | `tests/test_iems_pcs_traps.c` (8 classes) + range class in `tests/test_iems_pcs_sink.c` A3c | v3 baseline column absent → Blocked |
| Coverage report | Implemented, generated | `tools/migration/g2_pcs/coverage.py`, output `docs/evidence/IEMS-G2/coverage.json` (10/10 bound, state shadow); startup capability coverage from `launch.json` via `iems_app_get_capability_coverage` | Counts are from the Modbus table only, not the absent v3 424-name table. The runtime gate state now comes from startup (`launch.json`); the coverage tool still takes `--state` (ISSUE §8.6) |

## 2. Gate lines

| Gate G2 line | Status | Evidence |
| --- | --- | --- |
| In-scope replay 100% | Blocked | No runnable v3 target/trace or v3 pin in this slice; route IEMS-G2-ORACLE requires both targets on the same input schedule |
| Two-run noise ledger, 0 unclassified | Blocked | Needs two real v3 runs; no synthetic substitute accepted (IEMS-G0-INPUTS invariant) |
| Traps fully covered | `Tested (fixture)` PASS | 9/9 classes below; each has a spec expectation and a rejected misport. The v3-baseline column of IEMS-G2-TRAPS stays Blocked |
| Independent expected value per slice | Partial | `docs/evidence/IEMS-G2/spec.md` derives every expectation from protocol/point-table rules; the independent verifier record (`verify.md`) is Blocked (non-implementer review) |
| Control command executions = 0 (shadow) | `Tested (fixture)` PASS | `test_iems_shadow_gate`: north/REST, node write, dispatch, emergency trip → 0 bus calls, 8005 unchanged; `test_iems_pcs_sink` A4: PCS command → 0 execution calls |
| Non-implementer review | Blocked | Owner iems-verifier; this evidence is implementer-produced |
| Evidence labelled Verified vs Tested, never mixed | PASS for this file | No `Verified` claim; proven lines are `Tested (fixture)` or `Tested (synthetic)` |

## 3. Trap matrix (spec expectations)

| Class | Vector | Expected (spec derivation) | Test |
| --- | --- | --- | --- |
| sign | FC4 I16 `0xFFFE` | -2 (two's complement); unsigned misport 65534 red | `test_trap_sign` |
| scale | raw -1234 for tag 1005 | -123.4 kvar (point table scale 0.1); no-scale -1234 red | `test_trap_scale` |
| endianness | registers `0x1234,0x5678` | 305419896 = 0x12345678 (ABCD); BADC 0x34127856 red | `test_trap_endianness` |
| BCD | bytes `0x12,0x34`, 2 decimals | 34.12 (DLT645 little-endian packed BCD); nibble-swap 43.21 red | `test_trap_bcd` |
| 32-bit split | registers `0x0001,0x0002` | 65538 = 1×65536+2; low-word-first 131073 and low-only 2 red | `test_trap_u32_split` |
| timestamp | 1_500_000_000 ns | 1500 ms; microseconds misport 1500000 red | `test_trap_timestamp` |
| quality | one raw sample quality=1 | `iems_samples_build` INVALID (boundary requires quality 0) | `test_trap_quality` |
| alias | `GRID_REACTIVE_POWER` / lowercase / `EMS.ActivePower` | 1005 / -1 / -1 (exact match, unmapped old name rejected) | `test_trap_alias` |
| range | PCS command +600 / -600 kW | execution and shadow ±500 kW (tag contract min/max in `iems_driver_adapter.c:591`); unclamped value red | `test_iems_pcs_sink` `test_a3_tag_contract_beats_rating` |

## 4. What changed in this slice

- `targets/iems/app/iems_capability_state.[ch]`: exact old/shadow/new parser,
  control gate (only `new` may control) and per-item coverage counter.
- `targets/iems/app/iems_capability_launch.[ch]`: strict `launch.json`
  (`iems-g5-launch/v1`) loader; missing file = all old; unknown keys, a
  non-literal state or a G5-derived flag that disagrees with the state fail
  boot. Wired in `iems_app_assemble` before node/execution-port creation; only
  `pcs_control: new` leaves downlink control open.
- `tests/test_iems_capability_launch.c`: missing/default, three states, the
  invalid-config matrix, startup state + coverage, and the old/shadow/new
  control gate with a wrapped execution port (0/0/1 writes).
- `tests/test_iems_capability_state.c`: parser/name/gate/coverage cases.
- `tests/test_iems_pcs_traps.c`: eight trap classes above, each asserting the
  correct decode and rejecting a realistic misport.
- `tests/test_iems_pcs_sink.c`: A3c extended with the negative range clamp
  (-600 → -500) so the range trap covers both contract directions.
- `tools/migration/g2_pcs/coverage.py`: generates `coverage.json` from the
  point table and cross-checks the point model + generated header; `--self-check`
  rejects a mutated name and an invalid state.
- `docs/evidence/IEMS-G2/spec.md`, this file, and generated `coverage.json`.
- CMake: new static sources and test targets.

## 5. Commands and focused results

Build root `/tmp/edgec-build/iems-g2-pcs`, `-j2`, focused targets only.

```sh
cmake -S . -B /tmp/edgec-build/iems-g2-pcs -GNinja -DCMAKE_BUILD_TYPE=Release \
  -DEDGEC_PRODUCT=iems
CCACHE_DISABLE=1 cmake --build /tmp/edgec-build/iems-g2-pcs --target \
  test_iems_capability_state test_iems_pcs_traps test_iems_pcs_sink \
  test_iems_shadow_gate -j2
ctest --test-dir /tmp/edgec-build/iems-g2-pcs \
  -R '^(test_iems_capability_state|test_iems_pcs_traps|test_iems_pcs_sink|test_iems_shadow_gate)$' \
  --output-on-failure
CCACHE_DISABLE=1 cmake --build /tmp/edgec-build/iems-g2-pcs --target \
  test_iems_vendor_semantics test_iems_point_model test_iems_pcs_settings \
  test_modbus_read_desc -j2
ctest --test-dir /tmp/edgec-build/iems-g2-pcs \
  -R '^(test_iems_vendor_semantics|test_iems_point_model|test_iems_pcs_settings|test_modbus_read_desc)$' \
  --output-on-failure
python3 -I tools/migration/g2_pcs/coverage.py --self-check
python3 -I tools/migration/g2_pcs/coverage.py --state shadow \
  --out docs/evidence/IEMS-G2/coverage.json
python3 ci/scripts/check_single_responsibility.py
python3 ci/scripts/check_doc_references.py --root .
```

Build note: ccache was 92% full and shared with two concurrent sessions, so
the focused build ran with `CCACHE_DISABLE=1` to avoid cache-lock IO
contention. Logs: `logs/iems-g2-configure.log`, `iems-g2-build-direct.log`,
`iems-g2-build2.log`, `iems-g2-build3.log`, `iems-g2-ctest.log`,
`iems-g2-ctest-support.log`, `iems-g2-traps.log`.

Results (2026-12-11, Release, iems product, x86_64):

- Configure: rc 0.
- Focused build: rc 0; only the four listed test binaries plus their closure
  were built (`-j2`). The first pass caught one test-only missing include
  (`edge_latest_value_port.h`); fixed, final build rc 0.
- Focused CTest: **4/4 passed, 0 failed, 0.79 s**:
  `test_iems_pcs_sink` Passed, `test_iems_capability_state` Passed,
  `test_iems_pcs_traps` Passed, `test_iems_shadow_gate` Passed.
- Supporting audit CTest: **4/4 passed**: `test_iems_pcs_settings`,
  `test_modbus_read_desc`, `test_iems_vendor_semantics`,
  `test_iems_point_model`.
- `test_iems_pcs_traps` direct run: 8/8 passed; printed values:
  sign -2, scale -123.4, endianness 305419896, u32-split 65538, BCD 34.12,
  timestamp 1500 ms, quality=1 rejected, alias exact-1005/lowercase-rejected.
- Range trap: `test_iems_pcs_sink` passed; A3c asserts +600 → 500 and
  -600 → -500 kW (1/17 cases in that binary).
- Coverage self-check: PASS (10 points, 10 bound, mutation and invalid state
  rejected). `coverage.json`: 10/10 bound, state shadow, new 0, coverage 0.000.
- `check_doc_references.py --root .`: rc 0.
- `check_single_responsibility.py`: rc 1, one pre-existing violation
  `targets/iems/app/iems_config_loader.c` (1510 > 1500 lines); not touched by
  this slice.

### 5.1 Reactive Q gap closure (2026-12-12)

Build root `/tmp/edgec-build/iems-g2-reactive-q`, Debug, `-j1`, fresh
directory, `CCACHE_DISABLE=1` to avoid shared-cache contention.

```sh
cmake -S . -B /tmp/edgec-build/iems-g2-reactive-q -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
CCACHE_DISABLE=1 ninja -j1 test_iems_strategy_samples test_iems_pcs_sink \
  test_iems_control_loop test_iems_app_observe \
  test_iems_pf_{alloc,command,core,cycle,decision,dispatch,fault,gain,gate,overshoot,safety,safety_loop,strategy}
flock /tmp/edgec-ctest.lock ctest --test-dir /tmp/edgec-build/iems-g2-reactive-q \
  -R '^(test_iems_strategy_samples|test_iems_pcs_sink|test_iems_control_loop|test_iems_app_observe|test_iems_pf_alloc|test_iems_pf_command|test_iems_pf_core|test_iems_pf_cycle|test_iems_pf_decision|test_iems_pf_dispatch|test_iems_pf_fault|test_iems_pf_gain|test_iems_pf_gate|test_iems_pf_overshoot|test_iems_pf_safety|test_iems_pf_safety_loop|test_iems_pf_strategy)$' \
  --output-on-failure
```

Results (fixture, measured):

- Configure rc 0; focused build 470/470 rc 0, 0 errors and 0 repository
  warnings.
- Focused CTest **17/17 passed, 0 failed, 0.89 s** (13 `iems_pf_*` plus the
  four named binaries).
- Direct runs rc 0: `test_iems_strategy_samples`, `test_iems_pcs_sink`,
  `test_iems_control_loop`, `test_iems_app_observe`.
- A8: q_avail 80 kvar from 100 kW rating at 60 kW (3-4-5); offline and
  full-power rows add 0. A9: q_avail 140, a 200 kvar request clips to 140 with
  weights 1/2 -> pct 70.0/100.0 and actual 116. A10: no roster clears, a
  malformed/rating-less row is ineligible, q 0. Observe C2a prints 80 kvar.
- Sink A13-A15: Q +80 and -40 reach `current_reactive_kvar` with 0 extra 8005
  writes; P+Q keeps the ±500 kW clamp; shadow denies with 0 execution and
  8005 unchanged; operator/stale Q denied.
- Affected neighboring suites **5/5 passed**: `test_iems_strategy_host`,
  `test_iems_coordinator_strategies`, `test_iems_runtime_port`,
  `test_iems_ev_chain`, `test_iems_strategy_group`.
- Guards rc 0: `check_single_responsibility.py --root .`,
  `check_composition_root_budget.py --root .`,
  `check_iems_point_mapping.py`, `check_doc_references.py --root .`,
  `check_iems_command_egress.py`, and
  `check_build_warnings.py --log .../build.log --root .`.
- Logs: `/home/power/worktrees/logs/iems-g2-reactive-q/{configure,build,
  build_incremental,ctest,guards_final}.log` and `test_iems_*_direct.log`.
- Still Blocked: no production PCS roster producer (the app passes the empty
  `iems_ev_input_port_t`), and no Q command tag/register or vendor
  `set_repower`; see §6 and §8.

### 5.2 Template-scoped DIDO selection (A-04 multi-device, 2026-12-12)

Handover known issue 7: the static catalog emitted the 10 wire-only DIDO
points for every Modbus device, so a multi-device site polled 40001..40010
once per device. Selection now follows the device template: only a device
whose `template/<name>.json` `read_reg[].tag` names a `DIDO_REG0..9` point
keeps the fixed wire block. Missing, unreadable or malformed templates select
no DIDO (DEC-05 templates absent); measurement selection, `iems_tag_map_fn`
and every 40001..40010 address are unchanged.

Build root `/tmp/edgec-build/iems-a04-dido-template-scope`, Debug, Ninja,
`-j1`, same product flags as §5.1.

```sh
cmake -S . -B /tmp/edgec-build/iems-a04-dido-template-scope -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
cmake --build /tmp/edgec-build/iems-a04-dido-template-scope --target \
  test_iems_template_catalog test_iems_config_loader test_iems_dido_alarm \
  test_iems_point_model test_iems_tag_map -j1
flock /tmp/edgec-ctest.lock ctest \
  --test-dir /tmp/edgec-build/iems-a04-dido-template-scope \
  -R '^(test_iems_template_catalog|test_iems_config_loader|test_iems_dido_alarm|test_iems_point_model|test_iems_tag_map)$' \
  --output-on-failure
```

Results (synthetic fixtures, measured):

- Configure rc 0; focused build 470/470 rc 0. The 39 build warnings are all
  the pre-existing vendored `quickjs.h`; `check_build_warnings.py --log
  .../build_focused.log --root .` rc 0 (0 new, 0 pinned). The `iems` product
  binary builds and links rc 0 with 0 warnings, and the
  `test_iems_config_loader_assembly` boot guard passes 1/1.
- Focused CTest 5/5 passed, 0 failed, 1.75 s. Direct TAP runs: template
  catalog 12/12, config loader 36/36 (includes both `test_load_apply*` cases).
- Multi-device matrix (`test_scope_template_declares_dido`,
  `test_scope_loader_multi_device`): DIDO-declaring template → 20 points
  (10 measurements + 10 DIDO at `MODBUS_NATIVE(40001..40010, 1)`, dense NONE);
  template without DIDO → 10 points, no DIDO; missing or malformed template →
  10 points, no DIDO.
- Single-device regression (`test_load_apply_single_device_dido`): one device
  with a DIDO-declaring template still yields 20 poll tasks, and tags 7001/7010
  route to bus 0, slave 1, `ModbusRTUHiCRC`.
- Runtime entry (`test_load_apply_entry`): the golden tree carries no
  `template/` files (DEC-05), so its poll tasks drop 22 → 12 (10 Modbus
  measurements + 2 CAN); the extra DIDO rows are gone.
- Guards rc 0: `check_single_responsibility.py --root .`,
  `check_composition_root_budget.py --root .`, `check_iems_point_mapping.py`
  (20 points verified), `check_doc_references.py --root .`,
  `check_build_warnings.py --log .../build_focused.log --root .`.
- Still Blocked: real DEC-05 DIDO templates are absent, so the declaration
  names are proven with synthetic templates only (`Tested (synthetic)`), not
  `Verified`; the production root without templates intentionally polls no
  DIDO.
### 5.3 Capability startup wiring (2026-12-12)

Worktree `/home/power/worktrees/iems-g2-capability-startup`, branch
`fix/g2-capability-startup`, base `b9cb8ea3`. Build root
`/tmp/edgec-build/iems-g2-capability-startup`, Debug, `-j1`, `CCACHE_DISABLE=1`
to avoid shared-cache contention with the parallel workers.

```sh
cmake -S . -B /tmp/edgec-build/iems-g2-capability-startup -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=iems -DENABLE_WEB_BUILD=OFF \
  -DPython3_EXECUTABLE=/home/edge/EdgeC/.venv/bin/python3
CCACHE_DISABLE=1 cmake --build /tmp/edgec-build/iems-g2-capability-startup --target \
  test_iems_capability_state test_iems_capability_launch test_iems_shadow_gate \
  test_iems_pcs_sink test_iems_app_teardown test_iems_alarm_startup -j1
flock /tmp/edgec-ctest.lock ctest --test-dir /tmp/edgec-build/iems-g2-capability-startup \
  -R '^(test_iems_capability_state|test_iems_capability_launch|test_iems_shadow_gate|test_iems_pcs_sink|test_iems_app_teardown|test_iems_alarm_startup)$' \
  --output-on-failure
```

Results (fixture, measured):

- Configure rc 0; focused build 473/473 rc 0, 0 errors, 0 repository warnings
  (the 39 raw `warning:` lines all come from the third-party
  `.local/.../quickjs/quickjs.h`; `check_build_warnings.py` reports no new
  violation).
- Focused CTest **6/6 passed, 0 failed, 5.82 s**: `test_iems_capability_state`,
  `test_iems_capability_launch`, `test_iems_shadow_gate`, `test_iems_pcs_sink`,
  `test_iems_app_teardown`, `test_iems_alarm_startup`.
- Direct `test_iems_capability_launch` run rc 0, 6/6 cases. Printed rejections:
  state `NEW` (`INVALID_VALUE`), root `extra` key and entry `typo` key
  (`UNKNOWN_KEY`), `state:new` with `new_write_enable:false`
  (`INVALID_VALUE`), schema `v2` (`UNSUPPORTED_SCHEMA_VERSION`), missing
  `capabilities` (`MISSING_REQUIRED`). Invalid `launch.json` makes
  `iems_app_assemble` return NULL.
- Startup log lines from the direct run:
  `pcs_control=shadow control=denied coverage new=1/3 (old 1 shadow 1)`,
  `pcs_control=old control=denied coverage new=0/1`,
  `pcs_control=shadow control=denied coverage new=0/1`,
  `pcs_control=new control=enabled coverage new=1/1`.
- Control gate with a wrapped `edge_api_write_tag_ex`: `old` rc -100 / 0
  writes, `shadow` rc -100 / 0 writes, `new` rc 0 / 1 write.
- Guards rc 0: `check_single_responsibility.py`,
  `check_composition_root_budget.py --root .`, `check_doc_references.py
  --root .`, `check_iems_point_mapping.py`, `check_build_warnings.py
  --log .../build.log --root .`.
- Logs: `/home/power/worktrees/logs/iems-g2-capability-startup/{configure,
  build,ctest,test_iems_capability_launch_direct,guard_*}.log`.
- Still Blocked: no v3-authoritative `old` run, no automatic bench switch and
  no v3 target; the G2 gate itself is not claimed.

## 6. BLOCKED items (exact)

1. Field PCS hardware (feilton/xiankong): register names/values, units,
   sign/scale, `Start`/`Stop` magic, `WorkMode` asymmetry and `StartReady`
   semantics are source-derived only (`docs/design/pcs-vendor-capabilities.md` §5).
2. Real inputs / DEC-05: 7 templates, north map, nodemap, EMS master/VLC,
   alarm definitions, IEC104 map, TOU calendar; the v3 424-name point table is
   absent. No synthetic file is presented as real input.
3. Real v3 target and traces: no v3 binary/trace pair on one input schedule,
   so replay 100%, first divergence and the two-run noise ledger cannot be
   produced (IEMS-G2-ORACLE).
4. `IEMS-G2-DRIFT`: the pin/affected-case report now exists in the migration
   workstream (`v3-pin.json` with 330 inputs, `drift_check.py --selftest`), but
   there is no real v3-authoritative trace pair or DEC-05 input to mark stale.
5. old/shadow/new bench: the in-repo startup switch is wired (launch.json ->
   boot gate, only `new` controls), but there is no v3-authoritative `old` run
   and no automatic switch/rollback on the bench; `IEMS_SHADOW_MODE` remains an
   independent runtime hard gate.
6. Live reactive dispatch: the in-repo path is wired and fixture-proven
   (roster -> q_avail/PF units -> PF command -> Q-only sink -> controller),
   but no per-PCS telemetry producer is linked (the app passes the empty
   `iems_ev_input_port_t`), so production `q_avail_kvar` stays 0 until
   P5-03e-C4. Hardware Q egress is also Blocked: the point table has no Q
   command tag/register and feilton/xiankong `set_repower` is unsupported
   (`docs/design/pcs-vendor-capabilities.md` §2-§5).
7. Non-implementer review (`verify.md`, independent expected-value record).

## 7. Remaining gaps and risks in this slice

- old/shadow/new comes from `EDGE_CONFIG_DIR/launch.json` at boot and only
  `new` controls; the file is read once, so there is no runtime switch and no
  benches-owned rollback path in the product.
- `coverage.json` is generated, but its state is still passed by the caller;
  the runtime gate state now comes from startup. The 10-point denominator is
  the Modbus table, not the missing v3 424-name table.
- Traps exercise the real decode pieces (driver, DLT645 codec, sample
  boundary, point model, PCS sink) but not one end-to-end PCS read function;
  the v3 baseline for each trap is Blocked.
- Wiring range/pf: read-side range is not enforced; only the 8005 control
  contract clamp is proven.
- `check_single_responsibility.py` is clean at this head (rc 0); the
  `iems_config_loader.c` size violation recorded in the 2026-12-11 run is no
  longer present.

## 8. Open ISSUES (reactive slice, spec-undefined decisions)

1. Per-cabinet scale weight is not present in the PCS roster producer yet; the
   unit weight follows the producer field and falls back to v3's 1.0. A site
   that needs unequal cabinet weights must supply `weight`.
2. The roster has no "cabinet enabled" flag; eligibility is `valid && online`.
   A disabled-but-online cabinet would still contribute q.
3. v3's 50 kW per-PCS rating fallback is not ported: `p_max_kw <= 0` is
   ineligible. The producer must supply the rating.
4. Q is station-level at the PCS controller. Per-PCS Q percentage allocation
   (`iems_pf_alloc` out_units) is not sent to devices; there is no Q tag or
   register and both pilot vendors' `set_repower` returns -1. Blocked.
5. The sink has no Q deadband or Q ramp of its own; the control loop sends a
   Q-only command only when the value changes and sends one 0 when the Q bit
   drops. v3 dispatches every cycle; this transport choice does not change the
   command value.
6. Q sign is carried unchanged from the PF meter coordinates. The field sign
   convention and scale are unverified (same residual as the P direction and
   `GRID_REACTIVE_POWER`).

### 8.1 Open ISSUES (capability startup slice, spec-undefined decisions)

1. The route/G2 spec do not name a product-side capability config file. This
   slice consumes the G5 launch artifact `EDGE_CONFIG_DIR/launch.json`
   (`iems-g5-launch/v1`) because it is the only defined per-capability state
   artifact; a bench that defines a different product input must revisit this.
2. The control gate uses the G5 manifest id `pcs_control`. The G2 coverage
   report names its capability `pcs-read`; the spec does not state whether they
   are one switch unit or how the two ids map. Other capability ids are parsed
   and counted but gate nothing in this slice.
3. `services.new.enabled`, `mode` and `generated_at` are accepted and
   type-checked but not consumed: the product binary is already the new service
   and the switch tool owns side selection. A bench relying on
   `services.new.enabled=false` to stop execution is not honoured here.
4. `old` and `shadow` share the existing `IEMS_WRITE_DENIED_SHADOW` return code
   and log line; the spec requires denial, not a distinct old code.
5. `coverage.py` still takes `--state` from its caller; the runtime state of
   record is now `launch.json`. Linking the generated point coverage to the
   startup config is not part of this slice.
