# DCU P6 Release Evidence — W2-02 DCU Production Closure

> Date: 2026-12-04 (UTC+8 host)
> Unit: `W2-02` · Branch: `feat/w2-02-dcu-closure` · Base: `61e40a1e`
> Environment: WSL2 Linux 6.6, x86_64, 4 cores; host/simulator only — no DCU hardware bench.
>
> **Labeling rule:** everything produced in this unit is **Tested (synthetic)** unless a real
> hardware bench SHA256 artifact is attached. `Verified` is **not** claimed for ESAM, real
> relay/DO actuation, or the 24 h board soak: no hardware was available (spec §5 non-goals).

## Release criteria (§7.7) — command and result per item

| # | Criterion | Command | Result | Label / Evidence |
|---|---|---|---|---|
| 1 | 26 classes in the object table; 514-OI catalog complete, zero OCR conflicts | `.local/linux-x86_64/bin/hx schema verify targets/dcu/mappings -o targets/dcu/generated --strict-stale`; `python3 scripts/extract_dcu_698_catalog.py --check`; `ctest -R '^test_dcu_698_catalog$'` | `schema verify ok` (byte-for-byte, 3 artifacts); catalog `--check` + `check_dcu_698_catalog.py` rc 0; catalog test PASS (`DCU_698_OBJECT_ROWS=514`, 150 ACL objects) | Tested (synthetic) · `logs/W2-02/hx-verify.log`, `logs/W2-02/release-ctest.log` |
| 2 | GET / SET / ACTION / Record / Report each have acceptance captures | `./acceptance/run.sh dcu`; focused unit suites (`test_dcu_698_axdr`, `test_dcu_698_record`, `test_dcu_698_report`, `test_dcu_698_appconn`) | not clean in this container; exact baseline parity: baseline `61e40a1e` = 1 failed / 34 passed, treatment = 1 failed / 34 passed (same `test_task_monitor_matches_bench_failures`, 90 s recovery timing; runs 1–2 hit the same pre-existing flaky test, run 3 matched baseline exactly). `dcu_acceptance` task 3/3; unit suites PASS (see `release-ctest.log`) | Tested (synthetic) · `logs/W2-02/acceptance-dcu.log` |
| 3 | Slave port extensions have an ADR; IEC104/Modbus scalar regression passes | ADR-0017 for the report port; `ctest -R 'test_driver_(iec104|modbus)|test_dlt698_wire_vectors'` | ADR present; regression tests PASS | Tested (synthetic) · `release-ctest.log` |
| 4 | Each class has a unit case and an acceptance criterion | `ctest -R '^test_dcu_698_(catalog|p4_matrix|appconn)$'` | PASS: catalog walks all 514 OIs / 26 classes; P4 matrix covers 9 classes end-to-end | Tested (synthetic) · `release-ctest.log` |
| 5 | ASAN / UBSAN / TSAN clean; `run_fanalyzer.py` no new reports | ASan/UBSan ctest below; TSAN blocked in WSL; `python3 ci/scripts/run_fanalyzer.py` | ASan 226/228 PASS (2 pre-existing environment failures, same as baseline); UBSan 226/228 PASS, 0 UBSan runtime errors; TSAN: **not run** (WSL `mmap_rnd_bits` read-only, recorded, not claimed); fanalyzer: 0 known findings, 0 new reports (rc 0) | Tested (synthetic) / environment-blocked · `logs/W2-02/asan-*`, `ubsan-*`, `fanalyzer.log` |
| 6 | Coverage not below directory floor | `python3 ci/scripts/check_coverage.py ...` | **Not run in this unit** (requires a `COVERAGE=ON` window build); full-CI-window item, not claimed | Not run · follow-up |
| 7 | 4096-meter P99 in budget; 24 h soak leak-free | `EDGE_PERF_GATE=1 ctest -R '^test_dcu_scale_benchmark$'`; 24 h soak harness | P99 1.535 ms / avg 0.928 ms / max 1.899 ms, threshold < 5 ms, 4,915,200 submits — PASS; 24 h board soak: **not run** (no hardware), not claimed | Tested (synthetic) / hardware-pending · `logs/W2-02/p99.log` |
| 8 | Power-loss, DB-corruption, clock-jump evidence | `ctest -R 'test_storage_powercut_resilience|test_anti_corruption_engine|test_clock_backward'` plus DCU SnF restart tests (`test_snf_restart`, `test_dcu_snf_wiring`, `test_dcu_698_report`) | 8/8 focused resilience tests PASS; SnF queue survives close/reopen; report queue survives simulated reboot | Tested (synthetic) · `logs/W2-02/ctest-p6-focused.log` |
| 9 | Unauthorized / replay / MAC-failure / control-interlock security cases | `./acceptance/run.sh dcu` (northbound ACL DAR 3, OI 8000 fail-closed DAR 2, SET authorization); `test_dcu_698_appconn`, `test_dcu_698_relay_control`, `test_dcu_control_path` | ACL/SET denial and OI 8000 fail-closed unit cases PASS; acceptance parity as criterion 2 | Tested (synthetic) · `acceptance-dcu.log`, `release-ctest.log` |
| 10 | Docs consistent with code | `python3 ci/scripts/check_doc_references.py --root .`; `python3 ci/scripts/check_architecture_graph.py --root .` | rc 0 (registry/tier/ACL docs updated; architecture baseline gains the reviewed `domain -> foundation` edge) | Tested (synthetic) · `logs/W2-02/docref.log` |
| 11 | This release report with command + result per criterion | This file | Present | — |
| 12 | `/no-comments` review record for every merged PR | Local-only Class 1 branch; planner audits the merge | N/A locally (no PR); noted for planner audit | N/A |

## W2-02 observables (raw logs)

1. `hx schema self-check` + `hx schema verify --strict-stale` → exit 0 (`logs/W2-02/hx-verify.log`).
2. Clean Release `-DEDGEC_PRODUCT=dcu` build + full `ctest` (excluding `app_platform_e2e`):
   build + `check_build_warnings.py` rc 0; ctest 226/228 PASS (73.30 s).
   The only failing tests are the two pre-existing environment/layout failures also present at
   baseline: `test_dds_cli_diagnostics` (expects `./tools/edge-cli`) and `test_sdk_conformance`
   (expects `sdk/conformance/vectors.json`) — identical baseline parity, unrelated to W2-02.
3. `acceptance/run.sh dcu` → not clean in this container; **exact baseline parity**: baseline
   `61e40a1e` 1 failed/34 passed and treatment run 3 1 failed/34 passed, both the same
   pre-existing `test_task_monitor_matches_bench_failures` recovery-timing flake;
   `dcu_acceptance` 3/3. Logs: `acceptance-base.log`, `acceptance-dcu-3.log`.
4. `check_formal.sh --strict --owner dcu` → `20 row(s), 23074 properties, rc 0`; negative strict →
   `9 mutation scripts rejected, 2 TLA+ invariants violated, rc 0` (`formal-dcu-strict-2.log`,
   `formal-dcu-negative-4.log`).
5. This file (all 12 criteria above).
6. `python3 ci/scripts/run_guard_selftest.py` → rc 0, all architecture/refutation/live checks pass,
   including the new `check_dcu_698_registry.py` positive copy + three tamper refutations
   (`guard-selftest-final-head2.log`).

## Hardware-gated items (not Verified)

| Item | Status | Why |
|---|---|---|
| ESAM secure session / MAC | HW_GATED, fail-closed DAR 2/5 | no ESAM module on this host |
| OI 8000 real relay/DO actuation | HW_GATED unless `DCU_RELAY_DO_GPIO` backend is attached; unit-tested with an injected HIL port | no relay board; success requires readback verification |
| 24 h board soak / power-loss on hardware | not run | host-only |
