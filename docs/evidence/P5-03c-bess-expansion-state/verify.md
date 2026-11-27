# P5-03c BESS expansion state verify

Goal: the EV phase needs a real `bess_active` producer. v3
`ChargingPilesControl_BessHandler` decides BESS expansion activation from PCS
mode and grid power, but EdgeC has no equivalent, so the EV consumer can only
pass `false`. This slice ports the PCS mode filter and the active/trigger arms
into one pure, caller-state step. It returns `active` and the stabilized mode.
It computes no power, reads no clock and touches no device.

Baseline `1f9540bd` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03c-bess-exp/wt`, branch `worktree-P5-03c-bess-exp`. Not pushed,
not merged.

## Commits

- Red `18e2edd4`. Header contract, BAD_CONFIG stub, A1-A7 tests and both CMake
  entries. Focused ctest rc=8, 7/7 cases failed.
- Green `2f5d64d7`. Implementation, plus one test-side invariant fix: the
  backwards-clock invariants now skip `enable == false`, whose contract zeroes
  the state. Focused ctest rc=0, 7/7 passed.
- Evidence: this file, committed after the runs below.

Production files: `cmd/iems/iems_bess_expansion_state.h` (contract),
`cmd/iems/iems_bess_expansion_state.c`, `tests/test_iems_bess_expansion_state.c`,
one line in `cmd/iems/CMakeLists.txt` and three lines in `tests/CMakeLists.txt`.
The tracked root `verify.md` belongs to the P5-03b c8 slice and was not touched.
This slice keeps its evidence in its own file, following
`verify-p5-03c-ev-filters.md`.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 data shape, state/in/out and status enums | `cmd/iems/iems_bess_expansion_state.h:57-94` |
| 2 BAD_CONFIG for NULL and non-finite grid/pcs/target/end, out zeroed, state unchanged | `cmd/iems/iems_bess_expansion_state.c:28-37` |
| 3 `enable == false` zeroes the state, reports inactive/IDLE | `cmd/iems/iems_bess_expansion_state.c:39-42` |
| 4 strict `pcs < -0.5` / `pcs > 0.5` / else IDLE | `cmd/iems/iems_bess_expansion_state.c:19-23` |
| 5 2000 ms mode stability with `pending_mode` and `mode_trigger_ms` | `cmd/iems/iems_bess_expansion_state.c:49-57` |
| 6a discharge activates before the switch | `cmd/iems/iems_bess_expansion_state.c:44-47` |
| 6b entry `abs(grid) >= target` and `mode != CHARGING`, 2000 ms, shared trigger | `cmd/iems/iems_bess_expansion_state.c:62-74` |
| 6c exit `grid < end` and `mode == IDLE`, 30000 ms, shared trigger | `cmd/iems/iems_bess_expansion_state.c:75-88` |
| 6d v3 switch reads active once; discharge promotion counts in the same call | `cmd/iems/iems_bess_expansion_state.c:59-61` |
| 7 output active/mode only, pure | whole `.c`, no IO, clock, global or allocation |

## Hand calculations

These values come from the ticket rules and v3, not from a run of the module.

A2 discharge. State zero, `pcs=1.0`, `grid=10`, `target=20`, `end=5`, `now=0`.
`1.0 > 0.5` promotes `active=true` before the mode filter. The sample is
DISCHARGING, so `pending_mode=DISCHARGING` and `mode_trigger_ms=0`; mode stays
IDLE because `0 - 0 < 2000`. The switch sees active and runs the exit arm.
`10 < 5` is false, so `trigger=false` and active stays true. At `now=1000` with
`pcs=0.2`, pending resets to IDLE at 1000, mode is still IDLE, `10 < 5` is
false, so active stays true.

A2 same-call exit arm. State zero, `pcs=1.0`, `grid=0`, `end=5`, `now=1000`.
The promotion sets active first. The exit arm then sees `0 < 5` and mode IDLE,
so it latches `trigger=true` and `trigger_ms=1000`. The 30 s timer has 0 ms
elapsed, so active stays true. This is v3:422 running before the switch at
:429.

A3 entry. `grid=10`, `target=10`, `|10| >= 10`; mode is IDLE, not CHARGING.
At `t=1000` the arm latches `trigger_ms=1000`. `2999 - 1000 = 1999 < 2000`,
so the output is still inactive. `3000 - 1000 = 2000 >= 2000`, so active
becomes true and the trigger clears. If the condition is lost at 2500 the else
arm clears the trigger; a new latch at 3000 fires only at `3000 + 2000 = 5000`.
Charging mode CHARGING fails `mode != CHARGING`, and its else arm clears the
trigger.

A4 exit. Active state, mode IDLE, `grid=4.9`, `end=5`, `pcs=0`. At `t=1000`
the arm latches `trigger_ms=1000`. `30999 - 1000 = 29999 < 30000`, so active
stays true. `31000 - 1000 = 30000 >= 30000`, so active becomes false and the
trigger clears. `grid=5.0` is not `< 5`, so no latch appears, and `t=40000`
stays active. The exit arm also requires stabilized mode IDLE. With mode
DISCHARGING and a `pcs=0` sample at 1000, pending becomes IDLE but mode stays
DISCHARGING for 0 ms, so the exit condition fails and the trigger stays clear.

A5 mode stability. `pcs=-1` at `t=0` sets pending CHARGING and
`mode_trigger_ms=0`. `1999 - 0 = 1999 < 2000`, so mode is IDLE. `2000 - 0 =
2000`, so mode is CHARGING. `pcs=0` at `t=2500` resets pending to IDLE and
`mode_trigger_ms=2500`. `4499 - 2500 = 1999` keeps CHARGING, and `4500 - 2500 =
2000` reports IDLE. After pending IDLE is latched at 3000, a call at 2500 has
`now < mode_trigger_ms`, so the mode cannot change; the call at 5000 completes
the 2000 ms.

## Timing and the 3 s comment

v3's comments at `strategy_chargingpile.c:352` and `:381` say the mode is
stable after 3 s, but the code at `:382` tests `now - trigger_time >= 2000`.
The module follows the code and uses 2000 ms. The header states the
discrepancy. Entry uses 2000 ms (v3:440), exit uses 30000 ms (v3:464), and
mode stability uses 2000 ms (v3:382). All three require `now >= since` before
the subtraction, so a backwards clock cannot wrap into a fire. A new latch
still writes `now` as its timestamp.

## Spec notes

The status type name in ticket rule 1, `iems_bess_status_t` with
`IEMS_BESS_OK`, already belongs to `cmd/iems/iems_bess_aggregate.h:43-53` with
a different enum. Defining it again would break any translation unit that
includes both headers. The module uses `iems_bess_expansion_status_t`,
`IEMS_BESS_EXPANSION_OK` and `IEMS_BESS_EXPANSION_BAD_CONFIG`. The function
name stays `iems_bess_expansion_step`.

v3:429 evaluates `switch (bess_manager->active)` once. The discharge promotion
at :422 runs before it, so an immediate activation also runs the exit arm in
that call. An activation from the 2 s entry arm inside case INACTIVE does not
run the exit arm until the next call. The module keeps this with
`switch_active` at `.c:61`. A2's third sub-case pins the discharge path.

Ticket invariant "a discharge tick ends active" has one exception under rule
6c. During the first 2000 ms of discharge the stabilized mode can still be
IDLE. If a 30 s exit latch is already running and expires on that tick, the
exit condition `grid < end && mode == IDLE` holds and the module deactivates
even though `pcs > 0.5`. Example: state `active=true, trigger=true,
trigger_ms=0, mode=IDLE`; input `grid=4.9, end=5, pcs=1.0, now=30000`. v3:455-469
behaves the same way. The module follows rule 6c and v3, not the invariant's
parenthetical.

## Commands and raw results

All commands from `/tmp/iems-p5-03c-bess-exp/wt`. Logs are in
`/tmp/p5-03c-bess-exp-verify/`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0 (configure.log)

cmake --build build --target test_iems_bess_expansion_state -j"$(nproc)"
# red stub rc=0, 485 targets (build-red.log)
# green rc=0 (build-green.log, build-final.log)

LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_bess_expansion_state' --output-on-failure
```

Red run (`red.log`), rc=8:

```
1/1 Test #172: test_iems_bess_expansion_state ...***Failed    0.01 sec
[==========] tests: 7 test(s) run.
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 7 test(s), listed below:
...
 7 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
```

Green run (`green.log`), rc=0:

```
1/1 Test #172: test_iems_bess_expansion_state ...   Passed    0.01 sec
100% tests passed, 0 tests failed out of 1
```

Direct binary (`green-verbose-final.log`), rc=0:

```
[==========] tests: 7 test(s) run.
A7 property cases=10000 steps=16 failing_cases=0 failures=0
[  PASSED  ] 7 test(s).
```

Test count: 7 cases. A7 runs 10,000 random cases with 16 steps each, 160,000
state transitions against the independent reference below. The reference starts
at `tests/test_iems_bess_expansion_state.c:460` and implements the ticket rules
without calling the module.

Verdict: VERIFIED. Proposition: the module reproduces the hand-computed
A1-A7 outputs, matches the independent reference over 10k random cases with
backwards clocks, every A8 mutation turns its intended case red, and the six
guards stay green. Baseline red, treatment green, artifacts kept.

## Mutations (ticket A8)

Every mutation was applied to the committed green file, rebuilt, run, and
reverted with `git checkout --`. The final rebuild and run are green again
(`build-final.log`, `green-final.log`, rc=0). Logs are
`/tmp/p5-03c-bess-exp-verify/mutation-<id>.log`.

| id | mutation | expected red case | observed |
| --- | --- | --- | --- |
| a | `ENTER_DELAY_MS` 2000 -> 1999 | A3 at t=2999 | `MISMATCH A3 1999 ms out active=1 ... expected active=0`. A3 failed. A7 had 0 failing cases because random clocks rarely hit exactly 1999 ms. ctest rc=8 |
| b | exit `grid < end` -> `<=` | A4 at grid == end | `st.trigger is not false` after the grid == end tick. A4 and A7 failed, A7 failing_cases=5097. ctest rc=8 |
| c | drop `mode != CHARGING` from entry | A3 charging block | `MISMATCH A3 charging blocks out active=1 ... expected active=0`. A3 and A7 failed, A7 failing_cases=1698. ctest rc=8 |
| d | drop the enable-off `memset` | A1 enable off | `MISMATCH A1 enable off state not zero`. A1 and A7 failed, A7 failing_cases=6064. ctest rc=8 |
| e | `MODE_STABLE_MS` 2000 -> 3000 | A5 at t=2000 | `MISMATCH A5 2000 ms out ... mode=IDLE expected CHARGING`. A5, A6 and A7 failed, A7 failing_cases=150. ctest rc=8 |
| f | drop the discharge promotion | A2 discharge tick | `MISMATCH A2 discharge tick out active=0 ... expected active=1`. A2, A6 and A7 failed, A7 failing_cases=9286. ctest rc=8 |

All six mutations were reverted. `git status` is clean after the final run.

## Guards (ticket A9)

All six rc=0 after the green build. Logs are `guard-*.log`.

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

## Residuals

- No caller is wired. The EV phase still fills `bess_active=false` until a
  follow-up slice connects the producer.
- No power target, `overload_check`, `EXPANSION_POWER`, `EXPANSION_STATUS`
  write or device read. No v3 trace comparison. These are ticket non-goals.
- The status type rename is the one interface deviation, forced by the
  existing `iems_bess_status_t` in `iems_bess_aggregate.h`.
- The switch interpretation and the discharge-exit corner are recorded under
  Spec notes. Both follow v3 and the ticket rules.
- Diff size is 820 lines (production 192, tests 624, CMake 4). This exceeds
  the ticket's <350 estimate. The production part is under 200 lines; the test
  part carries A1-A7 logging, the 10k property reference and the rollback
  invariants.
- Per the ticket, no full ctest, ASAN, formal run, gate suite or push was run.
