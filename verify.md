# P5-03c slice PF-cycle verify: one pure RUNNING tick composer (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-pf-cycle/wt`, branch `worktree-P5-03c-pf-cycle`,
base `integration-night-2026-11-27` `354cf634`. Not pushed, not merged.

- Red commit `5b96c376`: `iems_pf_cycle.{h,c}` contract + BAD_CONFIG stub,
  `tests/test_iems_pf_cycle.c` (14 tests), both CMakeLists.
- Green commit `66287b70`: the composition in `iems_pf_cycle.c`; the focused
  test binary passes 14/14, including the 10k property run.
- Amendment `c60c04c6` (interrogation): TO_STANDBY q_load refresh, the
  gate-sourced safety hold_s, the A9b id_updated test, A4b and the property
  STANDBY identity. The suite is now 16 tests; 9 mutations go red and restore
  green.
- Evidence commit follows this file (mutation logs and this verify).

## Goal

v3 `PF_STATE_RUNNING` (`src/ems/strategy/strategy_pf_ctrl.c:726-890`) is one
ordered tick over eight migrated pure modules. Without a composer each caller
re-invents the order and repeats the pitfalls in
`/home/edge/migration/pf-composition-audit-2026-11-28.md`. This slice adds one
pure `iems_pf_cycle_step()` plus `iems_pf_cycle_on_enter()`; callers feed
samples, config and per-unit state and get the verdict and the per-unit
percentages back. No control rule is new: every branch is the ticket's
five-column spec of the v3 order.

## Contract (ticket rule 4, amended)

```
a NULL st/cfg/in -> BAD_CONFIG (zero decision, no state access)
b running false -> INACTIVE, no sub-module, units/out may be NULL
c running input validation: count 1..64, units/out non-NULL, now_s >= 1,
  finite p/q/pf/q_pcc/q_avail -> else BAD_CONFIG, state unchanged
d target = iems_pf_target_calculate(cfg.safety.pf_target, in P/Q); in_band
e settle_track(q_pcc)
f gate: in_band, over_compensated, settled, landing in band; gate owns hold;
  TO_STANDBY refreshes q_load = q_pcc + q_last_cmd (v3 :734) and returns;
  HOLD/WAIT/BAD_CONFIG return here too
g q_load = q_pcc + q_last_cmd (old feedback)
h gain update only when gain_id_ready; id_updated
i safety: sample running, last_dispatch_s = 0; config is cfg.safety with
  hold_s = min(cfg.gate.hold_s, UINT32_MAX), the gate window as the single
  hold source; FAULT returns before the pair refresh
j pair refresh on id_updated or |dm| <= 0.50, then gain_id_ready = true
k BACKOFF: q = safety.q_cmd_next, overshoot prev refresh with skip=true,
  dispatch; failure NO_DISPATCH, never FAULT, no commit
l NORMAL: command plan (prev = delivered model), overshoot, standby exit
m dispatch: BAD_CONFIG -> BAD_CONFIG; dispatch_ok 0 -> FAULT; success commits
  alloc actual + q_last, hold=now, skip=false -> DISPATCH
```

`BAD_CONFIG` restores the whole state, including sub-state that advanced
before a late config rejection (gate settle cap, gate hold cap, command ramp
ratio). `committed` is true only for DISPATCH and a successful BACKOFF; every
other path keeps `q_cmd_model`/`q_last_cmd`.

## Independent arithmetic (spec-derived, never from a run)

Log `/tmp/p5-03c-pf-cycle-verify/independent-values.log`, run with
`python3 -I`:

```
qt(P=100,pf_target=0.97) = 25.062362435346852
q_tol = min(0.5*qt,0.30) = 0.3
q_edge = qt - q_tol = 24.76236243534685
A3 q_load refresh = q_pcc 0 + q_last 10 = 10.0
A5 ff = q_load 100 - q_target 0 = 100.0
A5 g_use (gain never identified) = 2.0, m = ff/2 = 50.0
A5 ramp_max = q_avail 1000 * 0.03 = 30.0
A5 pct = 30/1000*100 = 3.0 actual = pct/100*1000 = 30.0
A5b ramp_max = 10000*0.03 = 300.0 m stays 50
A5c q_load = 2+100 = 102.0 target = q_pcc 2 = 2, ff = 100, m = 50
A5c m_desired 50, plan after ramp = 10+30 = 40.0 alloc actual 40
A6 q_target = -q_edge = -24.76236243534685
A6 q_need = q_pcc -40 - q_target = -15.237637564653149
A6 ff = q_load -40 - q_target = -15.237637564653149
A6 q_fb = 1.0*(q_pcc - q_target)*0.30 = -4.571291269395944
A6 m = (ff+q_fb)/2 = -9.904464417024545
A7 backoff q = 10*0.75 = 7.5
A7 c = sqrt(1500^2) = 1500; pct = 7.5/1500*100 = 0.5
A7 actual = 0.5/100*1500 = 7.5
A9b dm = 10-0 = 10, dq = -6-0 = -6, g_raw = -dq/dm = 0.6
A9b plant after accept = 0.2*0.6+0.8*1.0 = 0.92
A12e dm = 10-0 = 10, dq = 90-95 = -5, g_raw = -dq/dm = 0.5
A12e new plant if wrongly accepted = 0.2*0.5+0.8*1.0 = 0.9
```

## A3/A4b/A5/A6/A7/A9b hand calculations

**A3 convergence exit** (`test_convergence_exit`). Settled gain at q_pcc 0,
`q_cmd_model=q_last=10`, `P=100`, `q_kvar=q_pcc=0`, `pf=0.97`. Target
`qt=25.0624`, edge 24.7624, `q_target=0`; in band, not over, settled and the
landing `(0+10-2*10)*1=-10` is in band. Gate TO_STANDBY. Per v3 `:734` it
refreshes `q_load = q_pcc + q_last = 0 + 10 = 10`, clears both gate timers,
keeps the old q and commits nothing. The A3 assert pins the 10.

**A4b single hold source** (`test_hold_single_source`). `cfg.safety.hold_s=31`,
`cfg.gate.hold_s=3`. With no gate hold the step reaches safety; the override
feeds `hold_s=3`, so safety validates and returns NORMAL, and the A5-shaped
command dispatches. Without the override safety sees 31 and returns
BAD_CONFIG. With `gate.hold_since_s=99` at `now=100` the gate returns HOLD
before safety, proving the gate window still works. This is mutation (i).

**A5 normal dispatch** (`test_normal_dispatch`). State `q_last_cmd=100`,
`q_cmd_model=0`, gain initial (`plant_gain_id=1.0`, never identified), first
sample (`have_prev=false`), `skip=true`. Input `P=100, q_kvar=0, q_pcc=0,
pf=1.0, q_avail=1000`, one unit `p_max=1000, p_cur=0, eligible,
failed=false`.

- target: `qt = 100*tan(acos(0.97)) = 25.0624`, `tol=0.30`,
  `edge=24.7624`, `q_al = 0*1 = 0`, `q_target = 0`, `q_need = 0`.
- gate: in band, but `over = |1.0| > 0.97+0.02 = 0.99` blocks the
  convergence exit; the first sample is not settled and
  `|q_cmd_model| = 0 <= 0.1` skips the settle gate, so PROCEED.
- `q_load = q_pcc + q_last = 0 + 100 = 100`; gain update skipped
  (`gain_id_ready=false`); safety NORMAL (`dm=0`).
- pair `|0-0| <= 0.50` -> `prev=0, pcc_prev=0`, then `gain_id_ready=true`.
- command: `g_use=2.0` (never identified),
  `gain_eff = 1.5*sqrt(acos(1)/acos(0.97)) = 0 -> clip 0.30`,
  `ff = 100-0 = 100`, `q_fb = 0.30*(0-0)*0.30 = 0`,
  `m = 100/2 = 50`, `ramp_max = 1000*0.03 = 30`,
  `|50-0| > 30` -> `q_cmd = 0+30 = 30`.
- dispatch: `c = sqrt(1000^2-0^2)=1000`, `pct = 30/1000*100 = 3.0`,
  `actual = 3.0/100*1000 = 30`, `q_last = 30*max(1.0,0.5) = 30`.
- commit `q_cmd_model=30, q_last=30`, `hold_since=now`, `skip=false`,
  verdict DISPATCH. A5b repeats with `q_avail=10000` (ramp cap 300): m=50 is
  not capped -> actual 50. A5c sets `q_cmd_model=10, q_cmd_model_prev=0`:
  `ff=102-2=100`, `m_desired=50`, ramp anchor 10 -> plan 40, alloc actual 40;
  the pair anchor 0 would give plan 30, so A5c pins the delivered model as the
  command anchor. Plan and actual are both 40 there, so A5c does not separate
  plan from actual; mutation (f) does that through the property.

**A6 overshoot standby** (`test_overshoot_standby`). `P=100`,
`q_kvar=q_pcc=-40`, `pf=0.97`, overshoot `{cross_count=1, q_need_prev=2}`,
`q_cmd_model=q_last=0`, `skip=false`.

- `q_al = -40*1 = -40 > edge 24.7624` -> `q_ref=-24.7624`,
  `q_target=-24.7624`, `q_need = -40 - (-24.7624) = -15.237637564653149`.
- gate: out of band, not over, settled -> PROCEED; `q_load=-40`; safety
  NORMAL; command m derives -9.9044 but is only planned.
- overshoot: `q_need*prev = -15.2376*2 < 0` and `|2| > 0.5`, so
  count 1->2: standby, count reset 0, `q_need_prev=-15.237637564653149`.
- STANDBY with no dispatch; `q_cmd_model`/`q_last_cmd` stay 0; both gate
  timers clear.

**A7 soft backoff** (`test_backoff`). Over-compensated `|pf|=1.0 > 0.99`,
`q_cmd_model=10`, `q_last=10`, settled gain, speed 0.75, one unit
`p_max=1500, p_cur=0`.

- safety BACKOFF: `|10| > 0.5` -> `q = iems_pf_apply_factor(10,0.75) = 7.5`
  (7.5 >= 0.5, not zeroed).
- alloc: `c = sqrt(1500^2)=1500`, `pct = 7.5/1500*100 = 0.5`,
  `actual = 0.5/100*1500 = 7.5`, `q_last = 7.5*max(1.0,0.5)=7.5`.
- commit and verdict BACKOFF, `hold_since=now`, skip stays true.
- all-failed variant: capacity exists (`weight_sum=1500`) but
  `dispatch_ok=0`, so alloc reports NO_DISPATCH; the cycle maps it to the
  NO_DISPATCH verdict, not FAULT, and commits nothing (`q` stays 10/10).

**A9b id_updated wiring** (`test_id_updated_wiring`). `gain_id_ready=true`,
`q_cmd_model=10, q_cmd_model_prev=0, q_pcc=-6, q_pcc_prev_eval=0`, safety
count 3, `P=100, q_kvar=-6, pf=0.97`, settled gain. Gate: in band, not over,
settled, but the landing `(-6+0-2*10)=-26` is outside the -25.0624 band edge,
so PROCEED.

- `q_load=-6`; gain update `dm=10`, `dq=-6`, `g_raw=0.6`, accepted:
  `plant = 0.2*0.6+0.8*1.0 = 0.92`, `gain_ever_id=true`, `id_updated=true`.
- safety: `dm=10 > 0.5`, `dq=6` is not below `0.5*10*0.3=1.5`, so the else
  branch sees `id_updated` and resets the count 3 -> 0; over is false ->
  NORMAL.
- pair refresh (id true): `q_cmd_model_prev=10`, `q_pcc_prev_eval=-6`.
- command `m=0` (ff and q_fb are 0), alloc actual 0, DISPATCH.
- The test pins count 0, plant 0.92, ever true and both pair fields. Forcing
  `sample.id_updated=false` keeps count 3 and the old pair, which is mutation
  (h).

**A12e first tick** (`test_first_tick_no_identify`). `gain_id_ready=false`,
`q_cmd_model=10, q_cmd_model_prev=0, q_pcc=90, q_pcc_prev_eval=95`:
`dm=10 >= 0.15`, `dq=-5`, `g_raw = 0.5` would be accepted and would move
the plant to `0.2*0.5+0.8*1.0 = 0.9`; because the pair step has not run the
cycle must skip the update. The test asserts plant 1.0 and `gain_ever_id`
false after the tick.

## Build and focused tests

Configure (ticket command, `rc=0`, `configure.log`):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

Red at `5b96c376` (stub), logs `red-build.log`, `red-run.log`, `red-ctest.log`:

```
$ cmake --build build --target test_iems_pf_cycle -j$(nproc)      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_cycle
                                                                  # rc=13
[==========] tests: 14 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 13 test(s), listed below:
[  FAILED  ] test_inactive
[  FAILED  ] test_on_enter
[  FAILED  ] test_convergence_exit
[  FAILED  ] test_hold
[  FAILED  ] test_normal_dispatch
[  FAILED  ] test_normal_no_ramp
[  FAILED  ] test_command_prev_is_model
[  FAILED  ] test_overshoot_standby
[  FAILED  ] test_backoff
[  FAILED  ] test_normal_fault
[  FAILED  ] test_noresp_fault
[  FAILED  ] test_first_tick_no_identify
[  FAILED  ] test_property_10k
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_cycle' --output-on-failure                     # rc=8
0% tests passed, 1 tests failed out of 1
```

`test_bad_config` passes against the BAD_CONFIG stub, as expected. The two
amendment tests (A4b, A9b) were added together with their fixes, so their
red evidence is the targeted mutation runs (i and h), not a second stub
commit.

Green after `c60c04c6`, logs `green-build.log`, `green-run.log`,
`green-ctest.log`, `fix-build.log`, `fix-run.log`, `fix-ctest.log`:

```
$ cmake --build build --target test_iems_pf_cycle -j$(nproc)      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_cycle
                                                                  # rc=0
[==========] tests: 16 test(s) run.
[  PASSED  ] 16 test(s).
[A11] property 10k: INACTIVE=505 HOLD=765 WAIT=3049 STANDBY=892 FAULT=1167
      BACKOFF=968 DISPATCH=1536 NO_DISPATCH=784 BAD_CONFIG=334
      counterexamples=0 | expect 0 counterexamples and every class exercised
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_cycle' --output-on-failure                     # rc=0
1/1 Test #152: test_iems_pf_cycle ...............   Passed    0.09 sec
```

Every scenario test prints one line per tick with verdict, target, committed,
`q_cmd_model`/`q_last_cmd`, alloc/safety action and the next sub-state; the
property run prints the same compact line per tick plus the class census.

Test count: 16 test functions; the property generator runs 10,000 ticks and
asserts verdict range, commit flags, feedback preservation, q_load identity
(now including the gate STANDBY path), q_last = model*dispatch_scale, out sum
= committed model, out-tail canaries, no-dispatch paths not writing out,
no-response count <= 4, per-scenario verdicts, determinism (same
state/cfg/input twice), and every verdict class exercised.

## 20 composition pitfalls -> code/test

| # | Pitfall (audit) | Handled by | Pinned by |
| --- | --- | --- | --- |
| 1 | dispatch q_last not effective | `iems_pf_dispatch_plan` (already fixed `a83f87fa`); cycle never computes q_last | A7, property `q_last == model*max(plant,0.5)` |
| 2 | decision RUNNING exit too early | cycle never calls `iems_pf_evaluate`; gate TO_STANDBY needs in band + not over + settled + landing in band, and refreshes q_load (v3 :734) | A3 (exit + q_load), A5 (over -> proceeds), A6 |
| 3 | decision in-band target uses hold q_last | target comes from `iems_pf_target_calculate` | A3/A5/A6 target fields |
| 4 | reactive_mode 0 / low P | caller's state machine; the cycle has no such input | scope note in header |
| 5 | FAULT recovery needs PCS online | caller; cycle only reports FAULT | A8, A9 |
| 6 | target/band glue missing | `iems_pf_target_calculate` (declared in `iems_pf_decision.h`) | A3/A5/A6 target asserts |
| 7 | settle first sample is one tick late | gain module owns it; cycle calls `iems_pf_settle_track` once | A5 (first sample not settled), A12e |
| 8 | no module state for gain_id_ready | explicit `iems_pf_cycle_state_t.gain_id_ready`; false until pair refresh | A12e, A9 (still false on early FAULT), A5/A7 (true after) |
| 9 | q_cmd_model must be alloc actual, not command plan | commit reads `dispatch.q_cmd_model`; command receives the old model as prev | A5/A5b plan == actual; A5c pins the model anchor (m_desired 50, plan 40, actual 40); mutation (f) commits the plan and the property catches it |
| 10 | backoff failure not FAULT; normal failure FAULT | backoff -> NO_DISPATCH; normal -> FAULT | A7-failed vs A8 |
| 11 | failure must not overwrite old feedback | only commit paths write q; `check_no_commit` | A7-failed, A8, A9, property |
| 12 | two-pass alloc / failed redistribution | out of scope: one alloc pass, caller feeds `units[].failed` | header + ticket non-goal |
| 13 | double hold (and a dead duplicate hold_s) | gate owns hold; safety gets `last_dispatch_s = 0` and `hold_s = gate.hold_s` (saturated) | A4, A4b, A7, A10-safety, property HOLD class |
| 14 | RUNNING entry reset | `iems_pf_cycle_on_enter` resets skip/overshoot/gate/q_load, keeps gain/safety | A2 |
| 15 | q_last held on exit | cycle returns verdict only; tests assert the old q stays | A3, A6 |
| 16 | units s vs ms | all cycle intervals are `now_s` seconds; target's unused `now_ms` stays 0 | struct/header, A4/A7 |
| 17 | decision q_last != v3 q_last_cmd | cycle has its own `q_cmd_model`/`q_last_cmd`; never uses decision state | struct + A5/A7 |
| 18 | overshoot trigger tick prev refresh | backoff calls `iems_pf_overshoot_step(..., skip=true)`; normal passes skip; on_enter clears | A6, A7, A2 |
| 19 | signed max_dispatch_pct telemetry | out of scope; alloc exposes only `max_abs_pct` | ticket non-goal |
| 20 | capacity/units ownership | input takes `q_avail_kvar` + `units[]`/`count`; no device read | every dispatch test |

## Mutations (nine run)

Script `/tmp/p5-03c-pf-cycle-verify/run_mutations.py`, summary
`mutation-summary.txt`, per-mutation `mutation-<name>-{build,run}.log` and
`mutation-<name>-restore-*` logs. Each mutation is applied to
`iems_pf_cycle.c`, the focused target rebuilt, the binary run, then the green
source restored and rebuilt.

| Mutation | Expected red | Observed failed tests | Restore |
| --- | --- | --- | --- |
| (a) gate HOLD bypassed (`break` into the normal path) | A4 | `test_hold`, `test_hold_single_source`, `test_property_10k` | 16/16 pass |
| (b) command prev = pair sample instead of delivered model | A5c | `test_command_prev_is_model` only | 16/16 pass |
| (c) normal dispatch failure falls through to commit | A8 | `test_normal_fault` | 16/16 pass |
| (d) backoff dispatch failure returns FAULT | A7 | `test_backoff`, `test_property_10k` | 16/16 pass |
| (e) gain identification ignores gain_id_ready on the first tick | A12e | `test_first_tick_no_identify` only | 16/16 pass |
| (f) commit the command plan output instead of the alloc actual | property | `test_property_10k` | 16/16 pass |
| (g) drop the TO_STANDBY q_load refresh | A3 | `test_convergence_exit`, `test_property_10k` | 16/16 pass |
| (h) force `sample.id_updated = false` | A9b | `test_id_updated_wiring` | 16/16 pass |
| (i) remove the gate hold_s override | A4b | `test_hold_single_source`, `test_bad_config` | 16/16 pass |

Every mutation produced `run_rc != 0`; every restore produced `run_rc == 0`
with `[  PASSED  ] 16 test(s).`

## Guards (rc)

```
check_no_dynamic_memory.py --root .   rc=0  No new violations
check_stack_usage.py --root .         rc=0  No new violations
check_alloc_null.py --root .          rc=0  No violations
check_component_boundary.py --root .  rc=0  clean
check_plane_isolation.py --root .     rc=0  No new violations
```

Logs `guard-check_*.log` (initial) and `fix-guard-*.log` (after amendment).

## Deviations and residuals

- There is no `cmd/iems/iems_pf_target.h`: the target helper was merged into
  `iems_pf_decision.h`/`.c` in base `354cf634`. The cycle includes it from
  there; no sub-module change.
- Ticket A12(b) is phrased as "command prev uses q_cmd"; in the composed API
  the two real anchors are the delivered model (correct) and the pair-refresh
  sample. The mutation uses the pair sample and reddens
  `test_command_prev_is_model` only. A5 and A5b have both anchors equal to 0,
  so they cannot see this mutation; they pin the command math, not the
  anchor.
- Ticket A12(e) reddens `test_first_tick_no_identify` only. The property run
  does not assert first-tick identification, so it cannot see that mutation.
- A5c's `m_desired` is 50 and the plan output after the ramp is 40; the alloc
  actual is also 40. Mutation (f) commits the command plan output and the
  property catches the resulting out-sum and q_last mismatches, so (f) is the
  command-plan-vs-alloc-actual separator.
- The safety step receives a copy of `cfg.safety` with
  `hold_s = min(cfg.gate.hold_s, UINT32_MAX)`. The gate is the single hold
  source; `safety.hold_s` no longer affects behavior or validation. The
  saturating conversion keeps an oversized gate window loud (safety rejects
  hold_s > 30) instead of wrapping into an accepted small value. A10-safety
  was updated to set `gate.hold_s = 31`.
- A7 with `p_max=1000` would quantize the backoff command 7.5 kvar to pct
  0.75 -> 0.8 -> actual 8.0 (alloc rounds one decimal). The test uses
  `p_max=1500`, where 7.5 kvar is exactly 0.5%, so the hand value stays 7.5;
  this is a fixture choice, not a behavior difference.
- `BAD_CONFIG` from a sub-module config (gate `settle_max_s=0`, gate
  `hold_s>30`, command `ramp_ratio=0`) rolls the whole state back, because the
  ticket invariant says BAD_CONFIG never changes state. The failure appears
  after gain/pair/q_load/safety advanced; the rollback is tested in
  `test_bad_config`.
- Out of scope per the ticket: decision/STANDBY/FAULT state transitions, IO,
  coordinator wiring, two-pass failed-unit redistribution (single pass; failed
  comes from the caller), signed `max_dispatch_pct` telemetry, v3 trajectory
  diff (P0-04a).
- Safety's HOLD branch stays compiled in the sub-module but is unreachable
  from the cycle (`last_dispatch_s=0`); the property HOLD class is the gate's.

## Files changed

- `cmd/iems/iems_pf_cycle.h` (new, 162 lines)
- `cmd/iems/iems_pf_cycle.c` (new, 213 lines)
- `tests/test_iems_pf_cycle.c` (new, 1160 lines, 16 tests + 10k property)
- `cmd/iems/CMakeLists.txt`, `tests/CMakeLists.txt` (registration)
- `verify.md` (this file)

The new-code diff is 1539 inserted lines, above the ticket's <800
expectation. The excess is the required test mass: per-tick
verdict/target/sub-state printing, 16 scenario tests, and the 9-scenario 10k
property with determinism checks. Implementation plus header are 375 lines.
