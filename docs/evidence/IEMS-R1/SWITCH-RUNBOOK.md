# IEMS-R1 cutover and kill-switch rollback runbook (W2-03)

Status of this procedure: `Tested (synthetic)` at the bench level in this
container (build + ctest + acceptance baseline parity + trace v2). Site
hardware execution is `BLOCKED` until real PCS/BMS/fire-panel evidence exists;
never label it `Verified` without a real site and SHA256-pinned binaries.

## 0. Preconditions

- R1 scope is the frozen list in `R1-SCOPE.md`; out-of-scope items are
  `OUT_OF_SCOPE_R1` and must not gate the cutover.
- A schema-valid `system_cfg.json` is present in `EDGE_CONFIG_DIR` with at least
  `schema_version: "1.0.0"`. `pcs_write_enable: false` for the dry run.
- The previous v3 unit/binary and its config tree are archived (read-only) on
  the same host, and you know the exact service unit name.
- A local console can reach the site's commissioning port.

## 1. Build and stage the R1 binary (one command)

```sh
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DEDGEC_PRODUCT=iems
cmake --build build -j"$(nproc)"
python3 ci/scripts/check_build_warnings.py --log build/build.log --root .
ctest --test-dir build --output-on-failure -E '^app_platform_e2e$'
```

The kill switch is configuration, not a rebuild: keep the staged binary and
the previous release side by side.

## 2. Dry run (writes closed)

1. Set `system_cfg.json` `pcs_write_enable: false`.
2. Start the R1 service. Expect the log line
   `IEMS control loop: write_enable=false ...` and no execution-port writes.
3. Drive the acceptance/commissioning checks; the strategy host must still
   publish decisions and the trace v2 replay must be green (see
   `parity-report.md`).

## 3. Cutover (writes open)

1. Stop the v3 unit; keep its archive.
2. Set `pcs_write_enable: true` in `system_cfg.json` (this file is strictly
   validated; a bad `soc_policy` order or cabinet count refuses boot).
3. Start the R1 service. Expect `write_enable=true (site=true watchdog/fire
   healthy=true)` and a first `[IEMS-AUDIT] kind=pcs_write_result
   status=verified` line after a strategy beat.
4. Verify the device response path: the audit line must say `verified`; a
   `failed`/`timeout` line means the command did not reach the device and the
   cutover is not complete.
5. Run the site checklist (grid meter, BMS SOC, PCS power, fire panel).

## 4. Kill switch — rollback

The kill switch has two levels; both are local and do not require a rebuild.

### 4a. Close the write gate (fastest, keeps telemetry)

1. Stop the R1 service.
2. Set `pcs_write_enable: false` (or restore the archived config file).
3. Start the R1 service; it boots with the gate closed and performs no PCS
   writes. Telemetry/UI remain available for diagnosis.

### 4b. Full revert to v3

1. Stop the R1 service.
2. Start the archived v3 unit with its archived config tree.
3. Confirm on the commissioning port that the v3 process answers and that no
   R1 process holds the PCS route.
4. Record the rollback time, the config file hash, and the last R1 audit line
   in the site log.

## 5. Fail-closed behaviours to expect

| Situation | Behaviour |
|---|---|
| `system_cfg.json` invalid (order, type, unknown `soc_policy` key) | boot aborts with a `system_cfg.json...` error; no writes |
| no `system_cfg.json` | defaults, `write_enable=false` |
| watchdog degraded | gate closes; strategy writes stop; SAFETY stop still bypasses |
| fire interlock trip | latched; mandatory verified zero through the SAFETY route; strategy/northbound PCS commands refused |
| no unique PCS route in `poll_tasks` | no command is sent (no guessed slave address), audit line `status=no_route` |
| execution response failed/timeout | not counted as verified; audit line shows the failure |

## 6. Evidence to capture at the site

- `system_cfg.json` SHA256 before/after cutover.
- R1 binary SHA256 and the `ctest`/warning logs from the staged build.
- The first `write_enable=true` line and the first
  `[IEMS-AUDIT] kind=pcs_write_result status=verified` line.
- The rollback drill log (4a or 4b) with timestamps.

Anything not captured on real hardware stays `Tested (synthetic)` or
`BLOCKED`.
