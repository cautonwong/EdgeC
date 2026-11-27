# P5-03c slice PF-state verify: one pure per-tick PF composition (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-pf-state/wt`, branch
`worktree-P5-03c-pf-state`, base `integration-night-2026-11-27` `b51a4c38`.
Not pushed, not merged. New files only: `cmd/iems/iems_pf_core.h`,
`cmd/iems/iems_pf_core.c`, `tests/test_iems_pf_core.c`, one source line in
`cmd/iems/CMakeLists.txt`, one test block in `tests/CMakeLists.txt`, and this
verify file. No sub-module (decision/cycle/fault/dispatch/gate/safety) was
modified.

Commit chain.

- Red `bc815704`: contract header, stub returning BAD_CONFIG, A1-A10 tests
  including the 10k property case, both CMake registrations.
- Green `671770ce`: first `iems_pf_core_step` composition.
- Pin `ace8b471`: a test pinning the first-pass decision FAULT_RECOVERED
  precedence.
- Verify `ecce9dd3`, style `2f3250f0`, docs `49996b5a`: evidence, formatting.
- Correction red `1a70b264`: FAULT stickiness tests and property invariants.
  Six tests and the property run fail against the first composition.
- Correction green `699bfda3`: sticky FAULT and the no-ramp entry tick.

Goal: compose the P2-03b decision state machine, the P5-03c RUNNING cycle and
the P5-03c FAULT ramp into one pure per-tick entry. The caller owns the state,
config, unit array and out array; the module performs no IO, reads no clock,
keeps no globals and allocates nothing.

## Corrected FAULT semantics

A carried FAULT is sticky. When the input decision state is FAULT, that tick
runs `iems_pf_fault_step` regardless of what the decision returned, including
FAULT_RECOVERED, and the decision state is written back as FAULT. Only the
fault step's zero branch may leave FAULT: RECOVERED to STANDBY, DISABLED, or
STAY. The delivered command therefore always ramps to zero before recovery
(v3 strategy_pf_ctrl.c:897-930).

Entering FAULT from another state does not ramp on that tick. Status is FAULT
with q_target 0, committed false, out_count 0, and `fault_step` is not called;
v3 detects the fault and breaks out of the state switch, so the next tick runs
the ramp. Units are required only on a tick that may dispatch, meaning
RUNNING or a FAULT tick whose input state is already FAULT.

## Commands and raw results

All commands from `/tmp/iems-p5-03c-pf-state/wt`.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```
rc=0; log `/tmp/p5-03c-pf-state-verify/configure.log`.

First red (`bc815704`):

```
cmake --build build --target test_iems_pf_core -j"$(nproc)"   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_core' --output-on-failure
```

rc=8; `/tmp/p5-03c-pf-state-verify/ctest-red.log`:

```
1/1 Test #155: test_iems_pf_core ................***Failed    0.00 sec
[==========] tests: 12 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 11 test(s), listed below:
```

Correction red (`1a70b264`) against the first composition, direct run:

```
[==========] tests: 13 test(s) run.
[  FAILED  ] tests: 6 test(s), listed below:
test_fault_entry_tick, test_fault_zero_branch, test_fault_sticky_ramp,
test_fault_recovered, test_meter_fault, test_property_10k
[A10] ... counterexamples=574
```

rc=6; log `/tmp/p5-03c-pf-state-verify/focused-red2.log`.

Correction green (`699bfda3`):

```
cmake --build build --target test_iems_pf_core -j"$(nproc)"   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_core'
```

rc=0; `/tmp/p5-03c-pf-state-verify/ctest-green2.log`; 13/13 tests. Per-tick
logs from `/tmp/p5-03c-pf-state-verify/focused-green2.log`:

```
[A1] DISABLED -> DISABLED reason=DISABLED verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=0 q_last=0
[A2] STANDBY -> STANDBY reason=IN_BAND verdict=INACTIVE committed=0 out_count=0 q_target=12 q_cmd=4 q_last=4
[A3-on_enter] STANDBY -> RUNNING reason=RUNNING verdict=WAIT committed=0 out_count=0 q_target=5 q_cmd=5 q_last=5
[A3-dispatch] STANDBY -> RUNNING reason=RUNNING verdict=DISPATCH committed=1 out_count=1 q_target=9.9 q_cmd=9.9 q_last=9.9
[A4] RUNNING -> RUNNING reason=IN_BAND verdict=WAIT committed=0 out_count=0 q_target=7 q_cmd=5 q_last=7
[A5] RUNNING -> STANDBY reason=LOW_POWER verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=5 q_last=5
[A6-entry] STANDBY -> FAULT reason=PF_OUT_OF_RANGE verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=10 q_last=10
[A6-entry-no-units] STANDBY -> FAULT reason=PF_OUT_OF_RANGE verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=0 q_last=0
[A6-zero] FAULT -> FAULT reason=FAULT_RECOVERED verdict=INACTIVE committed=1 out_count=0 q_target=0 q_cmd=0 q_last=0
[A7b] FAULT -> FAULT reason=FAULT_RECOVERED verdict=INACTIVE committed=1 out_count=1 q_target=5 q_cmd=5 q_last=5
[A7] FAULT -> STANDBY reason=FAULT_RECOVERED verdict=INACTIVE committed=1 out_count=0 q_target=0 q_cmd=0 q_last=0
[A8] STANDBY -> FAULT reason=METER_OFFLINE verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=0 q_last=0
[A10] property 10k: DISABLED=2715 STANDBY=2176 RUNNING=906 FAULT=2712 BAD_CONFIG=1491 fault_dispatch=987 committed=1260 counterexamples=0
```

The A9 sub-cases log `BAD_CONFIG` with `committed=0 out_count=0` and zero q
for: units missing on a RUNNING entry, NaN P, `now_s == 0`, units missing on
a carried-FAULT tick, unit count 65, unit count 0, and a cycle-level
BAD_CONFIG (safety hold window 31 s).

Guards (code tip `699bfda3`), each rc=0, logs
`/tmp/p5-03c-pf-state-verify/guard-*.log`:

| guard | rc | message |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

Final tree: header 136 lines, source 194, test 802, CMake 4; production code
is 330 lines. The 1136-line code change exceeds the ticket's <800 expectation,
carried by the 802-line test, which is smaller than the sibling
`test_iems_pf_cycle.c` (1160 lines).

## Independent hand calculations

Expected values come from the ticket spec, the corrected FAULT rule and the
v3 order, computed with Python (`math`) before the implementation was run;
the test asserts them with `NEAR 1e-9`. Shared PF arithmetic (ticket target
helper, v3 strategy_pf_ctrl.c:167-204):

```
theta_target = acos(0.97)              = 0.2455655175
qt           = 100 * tan(theta_target) = 25.0623624353
q_tol        = min(0.5 * qt, 0.30)     = 0.30
q_edge       = qt - q_tol              = 24.7623624353
```

### A3 (enter RUNNING, first tick dispatch)

Input `p=100`, `q=40`, `pf=0.93`, `pf_target=0.97`, `start_delay_s=0`,
one eligible unit `p_max=50`, `p_cur=0`, `q_avail=1000`, gain unidentified.

- decision: `|q*sigma| = 40 > qt`; STANDBY timer starts at `now_ms` and
  `elapsed 0 >= delay 0` -> RUNNING, `q_target = q_edge = 24.7623624353`.
- `on_enter`: `q_load = q_kvar + q_last_cmd = 40 + 0 = 40`; skip_overshoot=1,
  gate timers 0, overshoot count/prev 0 (v3 :582-600).
- gain_eff: `theta_cur = acos(0.93) = 0.3763834823`; ratio 1.5327;
  `1.5*sqrt(ratio) = 2.07` clipped to 1.0.
- `g_use = 2.0` (gain_ever_id false -> IEMS_PF_GAIN_MAX).
- `ff = 40 - 24.7623624353 = 15.2376375647`
- `q_fb = 1.0 * (40 - 24.7623624353) * 0.30 = 4.5712912694`
- `m = (ff + q_fb) / 2.0 = 9.9044644170`; no q_avail clip (1000) and
  `ramp_max = 1000*0.03 = 30 > 9.9044`, so no ramp.
- allocation: `c = sqrt(50^2 - 0^2) = 50`, one unit -> `pct = m/50*100 =
  19.808928834` -> round to one decimal 19.8 -> `actual_q = 19.8/100*50 = 9.9`.
- dispatch scale `max(plant_gain_id=1.0, 0.5) = 1.0` -> `q_last = 9.9`.

Expected and asserted: DISPATCH, committed, out_count 1, `q_target=q_cmd=9.9`,
`out[0].pct=19.8`.

The `on_enter` test sets `cycle.q_last_cmd = 5` and asserts
`q_load_estimate == 45` after a WAIT tick. The gate WAITs because the settle
tracker has only seeded its first sample and `|q_cmd_model| = 5 > 0.1`
(v3 :756-765), so the gate returns before step g; only `on_enter` can have
written `q_load`.

### A4 (IN_BAND exit ignored)

Input `p=100`, `q=0`, `pf=0.98`, state RUNNING, `decision.q_last=7`,
`cycle.q_cmd_model=5`, `cycle.q_last_cmd=7`. `|0*sigma| = 0 <= qt`, so the
decision module returns `STANDBY` with `reason=IN_BAND` (asserted directly on
`iems_pf_evaluate`). The composition keeps the effective state RUNNING and
writes the decision state back as RUNNING. The cycle then takes the gate WAIT
branch as in A3 (unsettled, `|5|>0.1`), so the tick is RUNNING/WAIT,
committed false, out_count 0, `q_target = cycle.q_last_cmd = 7`.

### A6 entry tick (no ramp)

Input state STANDBY, `cycle.q_cmd_model=10`, `pf=1.2` -> decision
FAULT/PF_OUT_OF_RANGE. The effective state is FAULT, but because the input
state was not FAULT this is the entry tick: no `fault_step`, no dispatch, no
commit, `q_target 0`, and the 10 kvar command is retained for the next tick's
ramp. v3 detects the fault in the RUNNING/STANDBY case and breaks before the
FAULT case body. Asserted: committed false, out_count 0, out array untouched.
A second fixture with `units = NULL` proves the entry tick needs no unit array.

### A6 zero branch (sticky FAULT, q = 0.2)

Input state FAULT, `cycle.q_cmd_model=0.2`, `pcs_online=false`, `pf=0.95`
(the decision recovers, but stickiness keeps FAULT). `|0.2| <= 0.5` -> zero
branch; enabled && meter && pcs is false -> STAY. Expected and asserted:
FAULT/INACTIVE, committed, out_count 0, q_target = q_cmd = q_last = 0
(v3 :904-906).

### A7b (sticky FAULT ramps despite a decision recovery)

Input state FAULT, `cycle.q_cmd_model=10`, `meter_online=1`, `pcs_online=1`,
`pf=0.95`. Premise asserted directly on `iems_pf_evaluate`: the decision returns
STANDBY/FAULT_RECOVERED. Stickiness keeps FAULT, so `fault_step` runs:
`|10| > 0.5` -> STAY, `q_cmd = 10 * 0.5 = 5` (`|5| >= 0.5`), dispatch true
(v3 :899-902). `dispatch_plan(q=5, q_avail=1000)`: unit `c=50`,
`pct = 5/50*100 = 10.0`, `actual_q = 10/100*50 = 5.0`,
`q_last = 5.0 * max(1.0, 0.5) = 5.0`. Expected and asserted: FAULT/INACTIVE,
committed, out_count 1, q_target = q_cmd = q_last = 5.0, `out[0].pct = 10.0`,
next decision state FAULT.

### A7 (recovery only at zero)

Input state FAULT, `cycle.q_cmd_model=0`, enabled=1, `meter_online=1`,
`pcs_online=1`, `pf=0.95`. Stickiness keeps FAULT for this tick; the zero
branch sees `enabled && meter_ok && pcs_ok` -> RECOVERED: status STANDBY,
committed, q_target = q_cmd = q_last = 0, out_count 0, decision state STANDBY
(v3 :923-926).

## Mutations (A11, corrected set)

Nine mutants, each applied alone to `cmd/iems/iems_pf_core.c`, rebuilt
(`build_rc=0`), run with the ticket command (`ctest_rc=8`), then reverted and
re-run green (`restore ctest rc=0`). Logs
`/tmp/p5-03c-pf-state-verify/mutation-<id>-*.log`; summary
`/tmp/p5-03c-pf-state-verify/mutations-summary.log`.

| id | mutant | expected red | observed failed tests | rc |
| --- | --- | --- | --- | --- |
| a | IN_BAND condition `reason == NONE` (exit used) | A4 | test_in_band_ignored | 8 |
| b | on_enter condition inverted (`prev == RUNNING`) | A3 | test_enter_running_on_enter, test_in_band_ignored | 8 |
| c | FAULT ramp only dispatches on RECOVERED (never) | A7b | test_fault_sticky_ramp, test_property_10k | 8 |
| d | RECOVERED mapped to the DISABLED branch | A7 | test_fault_recovered | 8 |
| e | cycle BAD_CONFIG writes `*st = cur` before returning | A9 | test_bad_config_rollback, test_property_10k | 8 |
| f | FAULT stickiness removed (`effective = decision.state`) | A7b | test_fault_recovered, test_fault_sticky_ramp, test_fault_zero_branch | 8 |
| g | entry guard made unreachable (ramp on the entry tick) | A6 entry | test_fault_entry_tick, test_meter_fault, test_property_10k | 8 |
| h | STANDBY `q_target` forced to 0 | A2 | test_standby_hold | 8 |
| i | HOLD/WAIT report `out_count = unit_count` | invariant | test_enter_running_on_enter, test_in_band_ignored | 8 |

## Deviations, spec conflicts, findings

1. **FAULT semantics corrected after review.** The first composition used the
   decision FAULT_RECOVERED exit as-is, which let a fault clear with a nonzero
   delivered command and skip the ramp. The correction makes a carried FAULT
   sticky, ramps every FAULT tick through `fault_step`, lets only the zero
   branch leave FAULT, and does not ramp on the entry tick (v3 :897-930).
   Red `1a70b264`, green `699bfda3`, tests A6 entry / A7 / A7b and the two new
   property invariants.
2. **"STANDBY/DISABLED never commit" vs A7.** A7 requires `committed=true` for
   the FAULT RECOVERED zero write. Resolved in favor of A7: the only committed
   non-RUNNING path zeroes `q_cmd_model`/`q_last_cmd` and never dispatches; the
   property test encodes exactly that.
3. **"out_count == count only on RUNNING dispatch" vs A6/A7b.** The FAULT ramp
   dispatch carries `out_count = count`. Resolved in favor of the acceptance
   criteria: `out_count == in->unit_count` on RUNNING DISPATCH/BACKOFF and on a
   successful FAULT ramp dispatch, and 0 everywhere else.
4. **Validation clarifications applied.** `now_s == 0` is BAD_CONFIG on every
   tick (checked up front with the NULL/non-finite checks). Units are required
   only when the tick may dispatch: RUNNING, or a FAULT tick with input state
   FAULT (the ramp). The FAULT entry tick and every non-dispatch tick need no
   unit array. A9 covers the RUNNING and carried-FAULT unit checks; A6 entry
   covers the no-units entry tick.
5. **BAD_CONFIG status field.** The ticket pins `next_state` and the zero q;
   `status` is set to the input decision state because `next_state` is the
   input state. No test asserts a different value.
6. **Red-phase caveat.** In the first red phase 11 of 12 test functions were
   red against the always-BAD_CONFIG stub; `test_bad_config_rollback` passed
   against that stub because it happened to satisfy the rollback shape.
   Mutation (e) shows the test catches a real rollback failure. The correction
   red phase is fully meaningful: 6 of 13 fail against the first composition.
