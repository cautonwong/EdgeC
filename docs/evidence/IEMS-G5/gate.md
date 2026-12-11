# IEMS-G5 switchover and rollback gate evidence

Status: **tooling is `Tested (synthetic)`; the G5 gate is NOT passed.**
The real bench switchover, image copy-and-swap, and field hardware remain
`BLOCKED` (section 6). Nothing here is `Verified`.

Worktree: `/home/power/worktrees/iems-g5-switch` (EdgeC, branch
`feat/g5-switchover`). Local commit only; never pushed.

## 1. What this delivers

| Artifact | Path |
|---|---|
| Switch controller | `tools/migration/switch/run_switch.py` |
| Capability manifest (owner/state/evidence/last_parity) | `tools/migration/switch/capabilities.json` |
| Focused tests (7) | `tools/migration/switch/test_run_switch.py` |
| Generated launch config (runtime, next to the audit file) | `launch.json` |
| Append-only audit (runtime) | `switch-audit.jsonl` |

The manifest is seeded from `docs/evidence/IEMS-R1/R1-SCOPE.md` (8 runtime
capabilities, owner `iems-dev`) and every row stays `old`: no real shadow run
has happened, so no row carries `last_parity` and no row may be lifted. The
real denominator must be extended with the G4 business capabilities and the
`IEMS-V3-MIGRATION-ROUTE` five-column scope before the bench gate (gap 6.7).

State machine and gates (`run_switch.py`):

- `switch --to shadow`: only `old -> shadow`; requires evidence; writes
  `authority: old`, `old_write_enable: true`, `new_write_enable: false`,
  `new_read_only: true` for each shadow capability.
- `switch --to new`: only `shadow -> new`; requires `last_parity.shadow_diff
  == 0` or a zero-diff `--parity-report` (accepts the `compare_traces.py`
  report shape `ok/missing/extra/mismatches`); writes `authority: new` and the
  single executing write gate.
- `kill`: one command, every capability back to `old`, new service disabled.
- `gate`: exit 0 only at coverage `new/total == 100%` **and** every
  `shadow_diff == 0` **and** evidence present.
- Coverage may only stay flat or rise; the audit validator rejects any
  backward transition or coverage regression that is not a `rollback: true`
  entry.
- The tool sends no control commands and starts no services. Shadow is a launch
  config mode only; `_dispatch()` in the selftest is a stub-service model, not
  an executor.

Audit line fields: `time`, `capability`, `transition` (`old->shadow`,
`shadow->new`, `new->old`), `coverage` (`new/total/pct`), `gate`
(`OPEN|PASS`), `gate_reasons`, `shadow_diff_max`, `rollback` (bool),
`rollback_cmd` (the exact one-command kill invocation), `states_after`.
Appends use `open("a")` + `fsync`; the tool never rewrites the file.
A manifest state that does not match the last `states_after` (hand edit without
an audit line) is refused with exit 2.

## 2. Commands and results

Focused tests:

```sh
cd /home/power/worktrees/iems-g5-switch
python3 -m unittest -v tools/migration/switch/test_run_switch.py
```

Result: `Ran 7 tests in 0.601s / OK` (log:
`/home/power/worktrees/logs/iems-g5-unittest.log`). The 7 tests cover the full
rollback drill, shadow read-only launch config, gate at 100% coverage,
nonzero/missing shadow-diff refusal, `old->new` refusal, manifest/audit drift
refusal, and backward-audit rejection.

Simulated drill (staged copies under `/tmp`, stub services, switch ->
shadow/new -> kill):

```sh
python3 tools/migration/switch/run_switch.py selftest
```

Result: `ok: true`, 27/27 checks (log:
`/home/power/worktrees/logs/iems-g5-selftest.json`), including
`shadow_new_executions_zero`, `no_double_write`, `audit_append_only`,
`audit_complete`, `audit_coverage_sequence` (`0,1,2,0`), and
`audit_gate_sequence` (`OPEN,OPEN,PASS,OPEN`) on a 2-capability manifest, plus
`launch_release_dirs` proving the launch config points at the staged
`partitions/A` and `partitions/B` copies.
The drill stages `stage/old` and `stage/new`, copies them to
`partitions/A` and `partitions/B`, and writes everything under
`/tmp/iems-g5-drill-*`; the directory is removed only when every check passes.

Checked-in manifest, honestly still old:

```sh
python3 tools/migration/switch/run_switch.py \
  --manifest tools/migration/switch/capabilities.json \
  --audit /tmp/iems-g5-gate/switch-audit.jsonl gate
```

Result: exit 1, `"status": "OPEN"`, `coverage 0/8`, reasons list every
capability as `no parity result`. This is the expected real state: no bench
shadow run has happened.

Synthetic lift + rollback on a `/tmp` copy of the same 8-capability manifest
(parity reports were synthetic zero-diff JSON; staged partition copies in
`/tmp`; the repository manifest was not modified):

```sh
D=/tmp/iems-g5-evidence
python3 tools/migration/switch/run_switch.py --manifest $D/capabilities.json \
  --audit $D/switch-audit.jsonl --launch-config $D/launch.json \
  --old-dir $D/partitions-A-old --new-dir $D/partitions-B-new switch --to shadow
# per capability:
python3 ... switch --to new --capability <id> --parity-report $D/parity-<id>.json
python3 ... gate    # exit 0, PASS at 8/8
python3 ... kill    # one command back to old
```

Audit coverage sequence (log:
`/home/power/worktrees/logs/iems-g5-evidence/switch-audit.jsonl`):

| line | capability | transition | coverage | gate | rollback |
|---|---|---|---|---|---|
| 1 | ALL | old->shadow | 0/8 | OPEN | false |
| 2 | pcs_control | shadow->new | 1/8 | OPEN | false |
| 3 | bms_aggregate | shadow->new | 2/8 | OPEN | false |
| 4 | grid_meter_southbound | shadow->new | 3/8 | OPEN | false |
| 5 | fire_interlock | shadow->new | 4/8 | OPEN | false |
| 6 | anti_backflow_tou_demand | shadow->new | 5/8 | OPEN | false |
| 7 | iec104_north_multiclient | shadow->new | 6/8 | OPEN | false |
| 8 | mqtt_northbound | shadow->new | 7/8 | OPEN | false |
| 9 | soc_policy | shadow->new | 8/8 | **PASS** | false |
| 10 | ALL | new->old | 0/8 | OPEN | **true** |

Sample audit lines (path shortened in `rollback_cmd`; the real field is the
quoted one-command kill invocation):

```json
{"time": "2026-12-11T07:31:54Z", "capability": "ALL", "transition": "old->shadow", "coverage": {"new": 0, "total": 8, "pct": 0.0}, "gate": "OPEN", "gate_reasons": ["coverage 0/8 < 100%", "pcs_control: no parity result"], "shadow_diff_max": null, "rollback": false, "rollback_cmd": "python3 .../run_switch.py ... kill", "states_after": {"pcs_control": "shadow", "bms_aggregate": "shadow", "grid_meter_southbound": "shadow", "fire_interlock": "shadow", "anti_backflow_tou_demand": "shadow", "iec104_north_multiclient": "shadow", "mqtt_northbound": "shadow", "soc_policy": "shadow"}}
{"time": "2026-12-11T07:31:56Z", "capability": "soc_policy", "transition": "shadow->new", "coverage": {"new": 8, "total": 8, "pct": 100.0}, "gate": "PASS", "gate_reasons": [], "shadow_diff_max": 0, "rollback": false, "rollback_cmd": "python3 .../run_switch.py ... kill", "states_after": {"pcs_control": "new", "bms_aggregate": "new", "grid_meter_southbound": "new", "fire_interlock": "new", "anti_backflow_tou_demand": "new", "iec104_north_multiclient": "new", "mqtt_northbound": "new", "soc_policy": "new"}}
{"time": "2026-12-11T07:31:56Z", "capability": "ALL", "transition": "new->old", "coverage": {"new": 0, "total": 8, "pct": 0.0}, "gate": "OPEN", "gate_reasons": ["coverage 0/8 < 100%"], "shadow_diff_max": 0, "rollback": true, "rollback_cmd": "python3 .../run_switch.py ... kill", "states_after": {"pcs_control": "old", "bms_aggregate": "old", "grid_meter_southbound": "old", "fire_interlock": "old", "anti_backflow_tou_demand": "old", "iec104_north_multiclient": "old", "mqtt_northbound": "old", "soc_policy": "old"}}
```

After `kill`, `launch.json` had `mode: old`, `services.old.enabled: true`,
`services.new.enabled: false`, and every capability
`authority=old, old_write_enable=true, new_write_enable=false`.

## 3. Invariant evidence

| Invariant | Evidence | Result |
|---|---|---|
| shadow never executes a control command | launch config `new_write_enable=false`/`new_read_only=true`; drill `_dispatch` returns `new_exec=0` on shadow | pass (synthetic) |
| control command executes exactly once (no double-write) | drill dispatches during shadow, new and kill; every dispatch has `old_exec+new_exec == 1` | pass (synthetic) |
| coverage monotonic | audit validator rejects backward transitions and non-rollback coverage regressions; 8-cap sequence `0..8` | pass |
| lift only on shadow diff 0 | `switch --to new` refuses `shadow_diff>0`, missing parity, `ok:false` reports (unit tests) | pass |
| G5 gate only at 100% + diff 0 | `gate` OPEN at 4/8, PASS at 8/8; checked-in manifest OPEN at 0/8 | pass |
| kill switch is one command | `... run_switch.py ... kill` resets all rows, disables the new service, and appends a `rollback: true` entry | pass (synthetic) |
| audit append-only and complete | append mode + fsync; byte-prefix check after kill; every line has all 8 guard fields; manifest drift refused | pass |
| no v3 started during switch | not testable in-repo; the tool starts no process at all | BLOCKED on bench |

## 4. Launch config contract

`launch.json` (schema `iems-g5-launch/v1`) is the launch parameter the
deployment layer consumes:

- `services.old.enabled` / `services.new.enabled`: which side may run at all.
- per capability: `state`, `authority` (`old|new`), `old_write_enable`,
  `new_write_enable`, `new_read_only`.

The intended bench mapping is: export `pcs_write_enable` for the new side from
`new_write_enable` (the existing `config/schema/system.schema.json` gate) and
start/stop the archived v3 unit from `services.old.enabled`. This mapping is a
deployment step, not enforced by the EdgeC binary (gap 6.5).

## 5. Files changed

- `tools/migration/switch/run_switch.py` (new)
- `tools/migration/switch/capabilities.json` (new, all `old`)
- `tools/migration/switch/test_run_switch.py` (new)
- `docs/evidence/IEMS-G5/gate.md` (this file)

## 6. BLOCKED / remaining gaps

1. **Real bench switchover — BLOCKED.** No real v3 unit + EdgeC site binary
   was cut over. Not proven on a bench: v3 is not started, control commands
   execute once, shadow-period EdgeC control executions are 0 measured from
   real logs, RTO measured with a clock.
2. **Image copy-and-swap — BLOCKED.** Only directory copies under
   `/tmp` were staged (`stage/old`, `stage/new` -> `partitions/A`,
   `partitions/B`). No disk image, no A/B partition, no bootloader switch, no
   failed-switch preservation of the old image.
3. **Field hardware — BLOCKED.** No real PCS, BMS, meter, fire panel, relay/DO,
   ESAM or serial bus. No HIL. In particular the PCS write path and the fire
   interlock are only covered by existing synthetic tests.
4. **Real v3 parity for the G5 denominator — BLOCKED.** The zero shadow diffs
   in this evidence are synthetic reports. Real v3 trajectories/devices/bench
   inputs are still missing (`IEMS-V3-MIGRATION-ROUTE` §5), and the checked-in
   manifest correctly carries no `last_parity`.
5. **Runtime per-capability shadow enforcement — GAP.** EdgeC has no C-level
   per-capability read-only mode; the tool emits the launch config and relies
   on the deployment layer / write gate (`pcs_write_enable`) to enforce it. The
   shadow read-only proof is a config-level stub-service simulation.
6. **Manifest denominator — GAP.** Seeded from the 8 R1-SCOPE capabilities
   only. G4 business capabilities and the full route/G0 inventory still need
   owner/evidence rows before a real 100% coverage claim.
7. **Audit durability — GAP.** Append-only is filesystem-level (root can
   truncate); no off-host/WORM copy, no hash chaining, no signed audit.
8. **CI wiring — GAP.** The 7 tests run manually; no ctest/CI job was added
   (this task explicitly excluded full CI).
9. **Drill realism — GAP.** The drill models services with
   `_dispatch()`; it does not start real v3/EdgeC processes, so it cannot catch
   a runtime write path that ignores the generated config.
10. **DEC-05 inputs — BLOCKED.** The 7 templates, north maps, nodemap, EMS
    master, alarm definitions and TOU calendars are still missing; field
    parity and real coverage stay blocked with them.

The G5 gate can only be declared after items 1-4 (and ideally 5-9) are closed
on the bench and the audit is captured from real launches.
