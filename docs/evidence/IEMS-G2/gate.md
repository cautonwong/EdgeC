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
| Point table | Implemented for 10 PCS read points, `Tested (fixture)` | Single source `targets/iems/mappings/iems_modbus_mapping.yaml` (20 rows = 10 measurements + 10 slotless DIDO), generated header, `targets/iems/app/iems_driver_adapter.c` view; guard `ci/scripts/check_iems_point_mapping.py` | v3 424 `dev.node` names and DEC-05 templates absent → Blocked; DIDO slots runtime-owned |
| Config (ems/lc/PF/EV/envelope) | Implemented, `Tested (fixture)` | `targets/iems/app/iems_pcs_settings.[ch]`; `tests/test_iems_pcs_settings.c` (17 cases); golden converted inputs under `tools/migration/golden/` | Real customer configs (DEC-05) absent → Blocked |
| Reactive power strategy | Partial, `Tested (fixture)` for the pure core | 13 PF test binaries / 167 cases: `iems_pf_decision`, `iems_pf_core`, `iems_pf_strategy`, `iems_pf_alloc`, `iems_pf_dispatch`, `iems_pf_safety*`, `iems_pf_gate`, `iems_pf_cycle`, `iems_pf_gain`, `iems_pf_command`, `iems_pf_fault`, `iems_pf_overshoot` | Closed loop feeds `q_avail_kvar = 0` and no PF units (`iems_strategy_samples.c:83-86`), and `iems_control_loop.c` has no `pcs_q` application; no live reactive dispatch |
| Observed north | Partial, `Tested (fixture)` | Observe-only beat `iems_app_observe.[ch]` + timer in `iems_app_lifecycle.c:123-163`; `tests/test_iems_app_observe.c` (18 cases), sample boundary `tests/test_iems_strategy_samples.c` (8 cases) | Read path proven on fixtures; no v3 replay/parity → Blocked |
| old/shadow/new bench | Partial | Shadow hard gate (`iems_node.c`, `iems_execution_adapter.c`, `iems_app.c`); `tests/test_iems_shadow_gate.c` (9 cases), `tests/test_iems_pcs_sink.c` A4 | New capability-state primitive added; no v3-authoritative `old` bench, no startup old/new switch, no v3 target → Blocked |
| G2 traps | Implemented, `Tested (fixture)` | `tests/test_iems_pcs_traps.c` (8 classes) + range class in `tests/test_iems_pcs_sink.c` A3c | v3 baseline column absent → Blocked |
| Coverage report | Implemented, generated | `tools/migration/g2_pcs/coverage.py`, output `docs/evidence/IEMS-G2/coverage.json` (10/10 bound, state shadow) | Counts are from the Modbus table only, not the absent v3 424-name table; state is a caller argument until startup wiring lands |

## 2. Gate lines

| Gate G2 line | Status | Evidence |
| --- | --- | --- |
| In-scope replay 100% | Blocked | No runnable v3 target/trace or v3 pin in this slice; route IEMS-G2-ORACLE requires both targets on the same input schedule |
| Two-run noise ledger, 0 unclassified | Blocked | Needs two real v3 runs; no synthetic substitute accepted (IEMS-G0-INPUTS invariant) |
| Traps fully covered | `Tested (fixture)` PASS | 9/9 classes below; each has a spec expectation and a rejected misport. The v3-baseline column of IEMS-G2-TRAPS stays Blocked |
| Independent expected value per slice | Partial | `docs/evidence/IEMS-G2/spec.md` derives every expectation from protocol/point-table rules; the independent verifier record (`verify.md`) is Blocked (non-implementer review) |
| Control command executions = 0 (shadow) | `Tested (fixture)` PASS | `test_iems_shadow_gate`: north/REST, node write, dispatch, emergency trip → 0 bus calls, 8005 unchanged; `test_iems_pcs_sink` A4: PCS command → 0 execution calls |
| Non-implementer review | Blocked | Owner iems-verifier; this evidence is implementer-produced |
| Evidence labelled Verified vs Tested, never mixed | PASS for this file | No `Verified` claim; all proven lines are `Tested (fixture)` |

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
- `tests/test_iems_capability_state.c`: parser/name/gate/coverage cases.
- `tests/test_iems_pcs_traps.c`: eight trap classes above, each asserting the
  correct decode and rejecting a realistic misport.
- `tests/test_iems_pcs_sink.c`: A3c extended with the negative range clamp
  (-600 → -500) so the range trap covers both contract directions.
- `tools/migration/g2_pcs/coverage.py`: generates `coverage.json` from the
  point table and cross-checks the point model + generated header; `--self-check`
  rejects a mutated name and an invalid state.
- `docs/evidence/IEMS-G2/spec.md`, this file, and generated `coverage.json`.
- CMake: new static source and two test targets.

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
4. `IEMS-G2-DRIFT`: no pinned v3 tip/hash and no affected-case report.
5. old/shadow/new bench: no v3-authoritative `old` run, no automatic switch;
   the new state primitive is not wired to startup (`IEMS_SHADOW_MODE` bool is
   still the runtime gate).
6. Live reactive dispatch: `q_avail_kvar` stays 0 and PF unit arrays stay
   NULL/0; `output.pcs_q_kvar` is computed but not applied by the control loop.
7. Non-implementer review (`verify.md`, independent expected-value record).

## 7. Remaining gaps and risks in this slice

- The capability state is a tested primitive, not a runtime switch: old/new
  selection, logging and rollback still need the switch harness.
- `coverage.json` is generated, but its state is passed by the caller; the
  10-point denominator is the Modbus table, not the missing v3 424-name table.
- Traps exercise the real decode pieces (driver, DLT645 codec, sample
  boundary, point model, PCS sink) but not one end-to-end PCS read function;
  the v3 baseline for each trap is Blocked.
- Wiring range/pf: read-side range is not enforced; only the 8005 control
  contract clamp is proven.
- `check_single_responsibility.py` reports one pre-existing violation
  (`targets/iems/app/iems_config_loader.c` 1510 > 1500 lines), unrelated to
  this slice; not modified.
