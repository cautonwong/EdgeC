# IEMS field kit — tools evidence

Date: 2026-12-12
Worktree: `/home/power/worktrees/iems-field-kit` (branch `fix/field-kit`,
base `ca8e3c8a`)
Tool commit: `3cdd5dc9` (all selftests below were run at this HEAD)
Scope: field tooling only. No product code, no `/home/edge` checkout, no
test-platform changes. `/home/edge/iems_v3` was read only to build the adapter
roster and the register/tag lists.

**Gate verdict: no field item is Verified.** The tools below are
`Tested (synthetic)`; every field row remains `BLOCKED` until the site returns
data/traces and signs acceptance. No synthetic trace is presented as real.

## 1. Delivered tools

| Item | Tool | Status | Selftest |
| --- | --- | --- | --- |
| 1. PCS register probe | `tools/migration/field/pcs_probe.py` + `profiles/feilton.json`, `profiles/xiankong.json` | Tested (synthetic) — mock Modbus TCP and PTY RTU | 31/31 |
| 2. IEC104 control point table | `tools/migration/field/iec104_port_map_check.py` + `templates/control_points.csv` | Tested (synthetic) — valid/invalid CSV/JSON, north map round trip | 27/27 |
| 3. RTO bench | `tools/migration/field/bench_rto.py` | Tested (synthetic) — `/tmp` stub drill over `run_switch.py` | 18/18 |
| 4. OPC UA PKI bootstrap | `tools/migration/field/pki_bootstrap.py` | Tested (synthetic) — local CA/server/client + negative configs | 13/13 |
| 5. Vendor trace contract | `tools/migration/field/vendor_trace_capture.md` | Document only; 24-adapter roster and schema, no capture claimed | n/a |

## 2. What the selftests prove

All commands were run at this worktree. Logs:
`/home/power/worktrees/logs/iems-field-kit/`.

| Run | Result | Log |
| --- | --- | --- |
| `python3 -m py_compile` (4 scripts) | PASS | `py_compile.log` |
| `pcs_probe.py --selftest` | 31/31 PASS | `pcs_probe-selftest.log` |
| `iec104_port_map_check.py --selftest` | 27/27 PASS | `iec104_port_map_check-selftest.log` |
| `bench_rto.py --selftest` | 18/18 PASS | `bench_rto-selftest.log` |
| `pki_bootstrap.py --selftest` | 13/13 PASS | `pki_bootstrap-selftest.log` |
| `pcs_probe.py --profile ... --list` (both profiles) | rc=0 | `profile-list.log` |
| `bench_rto.py --stub-ms 100 --out /tmp/iems-field-kit-rto-demo` | PASS (stub) | `bench_rto-demo.log`, `/tmp/iems-field-kit-rto-demo/rto-report.json` |
| `iec104_port_map_check.py --input /home/edge/iems_v3/config/iec104_config.json` | rc=2 (expected: flags a real duplicate) | `iec104-real-config.log` |
| `python3 ci/scripts/check_doc_references.py --root .` | rc=0 | `doc_refs.log` |

Positive and negative cases are included per tool: Modbus exception/timeout,
armed/unarmed writes and pre-I/O argument rejection; IOA 0 / duplicate /
out-of-range / bad type; bad manifest, missing manifest and stale work dir;
missing cert, cert/key mismatch, empty trust dir, world-readable key, tampered
cert and unsafe `--force`. Build-warning and SRP guards do not apply because
this change adds no C sources or build targets.

The RTO demo numbers (`stub_ms: 100`, controller plus stub per step,
~0.08–0.18 s) are **stub measurements**, not field RTO. The report carries
`claim` and `measured` fields saying so.

Read-only sanity check on the v3 snapshot: the validator accepts 178 points but
rejects `CA 1: duplicate IOA 16396 (EMS.DemandThreshold12 and EMS.Pmlmax)`,
matching the anomaly already recorded in `docs/design/iec104-point-table.md`.
The field must resolve that duplicate before converting the table; the tool
does not silently drop either point.

## 3. Field rows that remain BLOCKED

These tools reduce the field work to supplying data/executing probes; they do
not close the rows:

1. PCS Modbus register addresses, units, sign/scale, `StartReady`/`StopState`
   other values, Start/Stop magic byte order and model scope — no addresses or
   live readings in the repository.
2. IEC104 real RemoteCtrl/RemoteRegu point table — site xlsx absent; only the
   IOA 0 sentinel row exists in-product. The tool validates/converts the table
   once the site provides it.
3. Real switchover RTO — the bench's service apply is a stub; no service was
   started/stopped.
4. Field PKI / OPC UA trust anchors — generation is local and self-signed;
   site CA policy and trust list are not decided.
5. Per-vendor real/recorded traces — no device, firmware or capture exists in
   the repository; the 24-adapter contract defines what to capture.

## 4. Constraints honored

- Tools read/write only `/tmp` or the explicit `--out` path.
- No real device is started or contacted; selftests use localhost mocks/PTY.
- Product C code and CMake are unchanged.
- No push; local commits only.
- Trace examples are schema sketches inside Markdown, marked not evidence.

## 5. Where to start

- Tool index: `tools/migration/field/README.md`
- PCS probe: `tools/migration/field/pcs_probe.md`
- IEC104 map: `tools/migration/field/iec104_port_map_check.md`
- RTO bench: `tools/migration/field/bench_rto.md`
- PKI: `tools/migration/field/pki_bootstrap.md`
- Vendor traces: `tools/migration/field/vendor_trace_capture.md`
