# P5-03c slice PF-state verify: one pure per-tick PF composition (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-pf-state/wt`, branch
`worktree-P5-03c-pf-state`, base `integration-night-2026-11-27` `b51a4c38`.
Not pushed, not merged. New files only: `cmd/iems/iems_pf_core.h`,
`cmd/iems/iems_pf_core.c`, `tests/test_iems_pf_core.c`, one source line in
`cmd/iems/CMakeLists.txt`, one test block in `tests/CMakeLists.txt`, and this
verify file. No sub-module (decision/cycle/fault/dispatch/gate/safety) was
modified.

- Red commit `bc815704`: contract header, stub returning BAD_CONFIG, A1-A10
  tests including the 10k property case, both CMake registrations.
- Green commit `671770ce`: `iems_pf_core_step` composition.
- Pin commit `ace8b471`: one test pinning the decision FAULT_RECOVERED
  precedence (see Deviations 1).
- Style commit `2f3250f0`: clang-format only; 13/13 green after the reformat.

Goal: compose the P2-03b decision state machine, the P5-03c RUNNING cycle and
the P5-03c FAULT ramp into one pure per-tick entry. The caller owns the state,
config, unit array and out array; the module performs no IO, reads no clock,
keeps no globals and allocates nothing.

## Commands and raw results

All commands from `/tmp/iems-p5-03c-pf-state/wt`.

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```
rc=0; log `/tmp/p5-03c-pf-state-verify/configure.log`.

Red (`bc815704`), stub + tests:

```
cmake --build build --target test_iems_pf_core -j"$(nproc)"   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_core' --output-on-failure
```

rc=8; log `/tmp/p5-03c-pf-state-verify/ctest-red.log`:

```
1/1 Test #155: test_iems_pf_core ................***Failed    0.00 sec
[==========] tests: 12 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 11 test(s), listed below:
```

Green (`671770ce`), implementation:

```
cmake --build build --target test_iems_pf_core -j"$(nproc)"   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_core'
```

rc=0; log `/tmp/p5-03c-pf-state-verify/ctest-green.log`. The focused run at
that commit (`focused-green.log`) is 12/12; at the pin commit `ace8b471` it is
13/13:

```
[==========] tests: 13 test(s) run.
[  PASSED  ] 13 test(s).
```

Per-tick logs (state transition, cycle verdict, committed, q), from
`/tmp/p5-03c-pf-state-verify/focused-green.log`:

```
[A1] DISABLED -> DISABLED reason=DISABLED verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=0 q_last=0
[A2] STANDBY -> STANDBY reason=IN_BAND verdict=INACTIVE committed=0 out_count=0 q_target=12 q_cmd=4 q_last=4
[A3-on_enter] STANDBY -> RUNNING reason=RUNNING verdict=WAIT committed=0 out_count=0 q_target=5 q_cmd=5 q_last=5
[A3-dispatch] STANDBY -> RUNNING reason=RUNNING verdict=DISPATCH committed=1 out_count=1 q_target=9.9 q_cmd=9.9 q_last=9.9
[A4] RUNNING -> RUNNING reason=IN_BAND verdict=WAIT committed=0 out_count=0 q_target=7 q_cmd=5 q_last=7
[A5] RUNNING -> STANDBY reason=LOW_POWER verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=5 q_last=5
[A6-ramp] FAULT -> FAULT reason=PF_OUT_OF_RANGE verdict=INACTIVE committed=1 out_count=1 q_target=5 q_cmd=5 q_last=5
[A6-zero] FAULT -> FAULT reason=PF_OUT_OF_RANGE verdict=INACTIVE committed=1 out_count=0 q_target=0 q_cmd=0 q_last=0
[A7] FAULT -> STANDBY reason=PF_OUT_OF_RANGE verdict=INACTIVE committed=1 out_count=0 q_target=0 q_cmd=0 q_last=0
[A8] STANDBY -> FAULT reason=METER_OFFLINE verdict=INACTIVE committed=1 out_count=0 q_target=0 q_cmd=0 q_last=0
[FAULT-return] FAULT -> STANDBY reason=FAULT_RECOVERED verdict=INACTIVE committed=0 out_count=0 q_target=0 q_cmd=10 q_last=10
[A10] property 10k: DISABLED=3557 STANDBY=3342 RUNNING=906 FAULT=953 BAD_CONFIG=1242 fault_dispatch=399 committed=644 counterexamples=0
```

The A9 sub-cases log `BAD_CONFIG` with `committed=0 out_count=0` and zero q
for: units missing on a RUNNING entry, NaN P, `now_s == 0`, units missing on
a FAULT tick, unit count 65, unit count 0, and a cycle-level BAD_CONFIG
(safety hold window 31 s).

Guards (code tip `2f3250f0`), each rc=0, logs
`/tmp/p5-03c-pf-state-verify/guard-*.log`:

| guard | rc | message |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

Diff `b51a4c38..2f3250f0`: 1072 insertions over 5 files (header 124, source
179, test 765, CMake 4). Production code is 303 lines; the ticket's <800
expectation is exceeded only by the test file, which is smaller than the
sibling `test_iems_pf_cycle.c` (1160 lines).

## Independent hand calculations

Expected values come from the ticket spec and the v3 order, computed with
Python (`math`) before the implementation was run; the test asserts them with
`NEAR 1e-9`. The shared PF arithmetic (ticket target helper, v3
strategy_pf_ctrl.c:167-204):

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
`iems_pf_evaluate`). Ticket rule 4 keeps the effective state RUNNING and
writes the decision state back as RUNNING. The cycle then takes the gate WAIT
branch as in A3 (unsettled, `|5|>0.1`), so the tick is RUNNING/WAIT,
committed false, out_count 0, `q_target = cycle.q_last_cmd = 7`.

### A6 (FAULT ramp)

Tick 1: state FAULT, `cycle.q_cmd_model=10`, `enabled=1`,
`meter_online=1`, `pcs_online=1`, `pf=1.2` (decision stays
FAULT/PF_OUT_OF_RANGE, the only decision FAULT reason with meter and PCS
healthy). `fault_step`: `|10| > 0.5` -> STAY, `q_cmd = 10 * 0.5 = 5`
(`|5| >= 0.5`), dispatch true (v3 :899-902).
`dispatch_plan(q=5, q_avail=1000)`: unit `c=50`, `pct = 5/50*100 = 10.0`,
`actual_q = 10/100*50 = 5.0`, `q_last = 5.0 * max(1.0, 0.5) = 5.0`.
Expected and asserted: FAULT/INACTIVE, committed, out_count 1, q_target = q_cmd
= q_last = 5.0, `out[0].pct = 10.0`.

Tick 2: state FAULT, `cycle.q_cmd_model=0.2`, `pcs_online=0`.
`|0.2| <= 0.5` -> zero branch; enabled && meter && pcs is false -> STAY.
Expected and asserted: FAULT/INACTIVE, committed, out_count 0,
q_target = q_cmd = q_last = 0 (v3 :904-906).

### A7 (FAULT recovery)

State FAULT, `cycle.q_cmd_model=0`, enabled=1, `meter_online=1`,
`pcs_online=1`, `pf=1.2` (keeps the decision in FAULT). The fault zero branch
sees `enabled && meter_ok && pcs_ok` -> RECOVERED: status STANDBY, committed,
q_target = q_cmd = q_last = 0, out_count 0, decision state STANDBY
(v3 :923-926). The `pf=1.2` construction is deliberate: with a healthy pf the
decision module itself returns STANDBY/FAULT_RECOVERED and the core never
reaches `fault_step`; see Deviations 1.

## Mutations (A11)

Seven mutants, each applied alone to `cmd/iems/iems_pf_core.c`, rebuilt
(`build_rc=0`), run with the ticket command (`ctest_rc=8`), then reverted and
re-run green (`restore rc=0`). Logs
`/tmp/p5-03c-pf-state-verify/mutation-<id>-*.log`.

| id | mutant | expected red | observed failed tests | rc |
| --- | --- | --- | --- | --- |
| a | IN_BAND condition `reason == NONE` (exit used) | A4 | test_in_band_ignored | 8 |
| b | on_enter condition inverted (`prev == RUNNING`) | A3 | test_enter_running_on_enter, test_in_band_ignored | 8 |
| c | FAULT ramp only dispatches on RECOVERED (never) | A6 | test_fault_ramp_dispatch, test_property_10k | 8 |
| d | RECOVERED mapped to the DISABLED branch | A7 | test_fault_recovered | 8 |
| e | cycle BAD_CONFIG writes `*st = cur` before returning | A9 | test_bad_config_rollback, test_property_10k | 8 |
| f | STANDBY `q_target` forced to 0 | A2 | test_standby_hold | 8 |
| g | HOLD/WAIT report `out_count = unit_count` | invariant | test_enter_running_on_enter, test_in_band_ignored | 8 |

Restored-tree ctest after every mutant: rc=0. `git status` clean before the
verify commit; no mutant was committed.

## Deviations, spec conflicts, findings

1. **Decision FAULT_RECOVERED preempts the fault ramp (open safety finding).**
   Ticket rule 4 uses every decision exit except IN_BAND as-is. `iems_pf_evaluate`
   returns FAULT -> STANDBY/FAULT_RECOVERED as soon as the meter is online and
   `|pf| <= 1`, regardless of the delivered command. So for state FAULT,
   `cycle.q_cmd_model = 10`, meter online, pf valid, the core takes the STANDBY
   branch and never calls `iems_pf_fault_step`; the 10 kvar command is retained
   and never ramped. Pinned by `test_fault_meter_return_skips_ramp` (log line
   `[FAULT-return] FAULT -> STANDBY ... q_cmd=10`). v3 :897-930 ramps first and
   only then checks recovery. The ticket's A6/A7 are consequently built with
   `pf=1.2` (decision PF_OUT_OF_RANGE) so the decision stays FAULT and the
   fault module owns the tick. This is the literal ticket rule, not a sub-module
   bug; the operator may want rule 4 to also keep RUNNING/FAULT owned by the
   cycle/fault while a nonzero command is delivered.
2. **"STANDBY/DISABLED never commit" vs A7.** The invariants section says
   STANDBY/DISABLED do not commit, but A7 requires `committed=true` for the
   FAULT RECOVERED zero write. Resolved in favor of A7: the only committed
   non-RUNNING path zeroes `q_cmd_model`/`q_last_cmd` and never dispatches; the
   property test encodes exactly that.
3. **"out_count == count only on RUNNING dispatch" vs A6.** A6 requires
   `out_count = count` on the FAULT ramp dispatch. Resolved in favor of A6:
   `out_count == in->unit_count` on RUNNING DISPATCH/BACKOFF and on a
   successful FAULT ramp dispatch, and 0 everywhere else.
4. **Coordinator clarification applied.** `now_s == 0` is BAD_CONFIG on every
   tick (checked up front with the NULL/non-finite checks). The unit array is
   required when the effective state is RUNNING or FAULT, so that check runs
   after the decision state is known. A9 covers both.
5. **BAD_CONFIG status field.** The ticket pins `next_state` and the zero q;
   `status` is set to the input decision state because `next_state` is the
   input state. No test asserts a different value.
6. **Red-phase caveat.** 11 of 12 test functions were red against the
   always-BAD_CONFIG stub; `test_bad_config_rollback` passes against that stub
   because an implementation that never mutates the state and zeroes q happens
   to satisfy the rollback shape. Mutation (e) shows the test does catch a real
   rollback failure.
