# P5-03c slice EV-active verify: pure live-v3 ACTIVE/STABLE adjust machine (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-active/wt`, branch `worktree-P5-03c-ev-active`,
base `integration-night-2026-11-27` `a54119e3`. Not pushed, not merged.

- Red commit `e397203f0abdbbf13142edc2521d3d2290057f8c` (`e397203f`):
  contract header, stub, A1-A10 tests, both CMake registrations.
- Green commit `e223f0ec1e5cc44442206b672bd5df8f3da5c94f` (`e223f0ec`):
  state-machine implementation, plus the BAD_CONFIG test comparing state
  fields instead of struct padding.
- Format commit `2a593073b88086db2c065f6e09fe5f073034142c` (`2a593073`):
  clang-format only, focused ctest re-run green. This verify file is the
  commit after it.

## Goal

Migrate only the ACTIVE arm of live v3
`src/ems/strategy/strategy_chargingpile.c:690-807` to a pure
`iems_ev_active_evaluate(cfg, state, input)`: per tick start from
`prev_target_kw`, derive `p_diff = max(cp_max - cp_cur, 0)`, then apply
overload first, the 8 s up latch with an adjust-only max clamp, the 60 s down
latch at the deadband midpoint with a min clamp, the 10 s deadband stable
timer, and the 10 s exit latch that emits `min_limit_kw` with
`to_inactive=true`. INACTIVE trigger, overload latch, BESS state, pile
allocation and IO stay out.

## Live v3 source and corrected branch mapping

`/home/edge/iems_v3/src/ems/strategy/strategy_chargingpile.c`:

- `:625-629` add floor 3.0, reduce fallback 7.0 below the clamped add.
- `:643-648` ratio outside (0,1] becomes 1.0.
- `:690-697` target starts at `prev_target_power`; `p_diff` floored at 0;
  `adjust_enable = bess_active ? grid_power_stable : true`.
- `:701-720` overload branch first, clears up/down/stable, adjusts from
  `floor(max_grid - expansion_start)`, floors at 0 and clamps the target at
  the min only.
- `:722-746` `p_diff < add` up latch, 8000 ms, adjust clamped to max, target
  is `cp_cur + adjust` and is NOT clamped to max.
- `:747-771` `p_diff > reduce` down latch, 60000 ms, midpoint
  `(add + reduce) / 2`, target floored at min.
- `:772-781` else arm clears up/down, stable after 10000 ms.
- `:783-806` exit latch at `cp <= 1.0`, 10000 ms, target min; cp > 1.0
  clears it.
- `:813` unconditional `prev_target_power = target_power`.

Branch mapping after the ticket correction: the deadband is `[add, reduce]`,
so `p_diff = 4 < add = 5` takes the UP branch, not STABLE. A1 therefore uses
`cp_max=107` (`p_diff=7` in `[5,10]`), and A3 uses `cp_max=104` to enter the
UP branch before `grid=400` drives `adjust=600`. A7 keeps `p_diff=4` but sets
`adjust_enable=false` through `bess_active=true, grid_power_stable=false`, so
it falls to the deadband/stable else arm. A2 is unchanged.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-active/wt`. Build parallelism is
`-j2` instead of `-j$(nproc)`: four cores are shared by parallel night
agents.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# configure rc=0 (/tmp/p5-03c-ev-active-verify/configure.log)
cmake --build build --target test_iems_ev_active -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_active' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_active

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

### Red first (`e397203f`, stub returns a zero decision)

Build rc=0; the stub compiles and links, then all twelve tests fail:

```
[==========] tests: 12 test(s) run.
[  PASSED  ] 0 test(s).
 12 FAILED TEST(S)
```

Direct run rc=12. Focused ctest rc=8 (`153 - test_iems_ev_active (Failed)`).
Raw: `/tmp/p5-03c-ev-active-verify/red-build.log`,
`red-direct.log`, `red-ctest.log`.

### Green (`e223f0ec`, re-confirmed after `2a593073`)

Build rc=0, direct run rc=0, focused ctest rc=0:

```
1/1 Test #153: test_iems_ev_active ..............   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1
```

The direct run prints every deterministic tick and the property summary:

```
A2-fire cp=100.000 cp_max=104.000 grid=950.000 thr=1000.000 max_grid=800.000 ovl=0 bess=0 gstable=0 now=9000  state={prev=100.000 up=1/1000 down=0/0 stable=0/1000 exit=0/0} -> status=0 target=150.000 inactive=0 reason=2 next state={prev=150.000 up=0/1000 down=0/0 stable=0/9000 exit=0/0}
A3 cp=100.000 cp_max=104.000 grid=400.000 thr=1000.000 max_grid=800.000 ovl=0 bess=0 gstable=0 now=9000  state={prev=100.000 up=1/1000 down=0/0 stable=0/0 exit=0/0} -> status=0 target=600.000 inactive=0 reason=2 next state={prev=600.000 up=0/1000 down=0/0 stable=0/9000 exit=0/0}
A5 cp=40.000 cp_max=120.000 grid=800.000 thr=1000.000 max_grid=800.000 ovl=0 bess=0 gstable=0 now=60000  state={prev=40.000 up=0/0 down=1/0 stable=0/0 exit=0/0} -> status=0 target=50.000 inactive=0 reason=4 next state={prev=50.000 up=0/0 down=0/0 stable=0/60000 exit=0/0}
A6-850 cp=100.000 cp_max=104.000 grid=1050.000 thr=1000.000 max_grid=850.000 ovl=1 bess=0 gstable=0 now=2000  state={prev=123.000 up=1/100 down=0/0 stable=1/5 exit=0/0} -> status=0 target=50.000 inactive=0 reason=1 next state={prev=50.000 up=0/100 down=0/0 stable=0/2000 exit=0/0}
A6-700 cp=100.000 cp_max=104.000 grid=1050.000 thr=1000.000 max_grid=700.000 ovl=1 bess=0 gstable=0 now=3000  state={prev=123.000 up=0/0 down=1/50 stable=1/5 exit=0/0} -> status=0 target=100.000 inactive=0 reason=1 next state={prev=100.000 up=0/0 down=0/50 stable=0/3000 exit=0/0}
property: 10000 ticks, runs=6234 overload=1270 unstable=2487 backwards=1014 exits=375 reasons[DEADBAND=1297 OVERLOAD=1224 UP=18 WAITING_UP=655 DOWN=43 WAITING_DOWN=5518 STABLE=870 VEHICLE_GONE=375], 0 violations
[==========] tests: 12 test(s) run.
[  PASSED  ] 12 test(s).
```

Raw: `/tmp/p5-03c-ev-active-verify/green-direct.log`,
`green-ctest.log`, `style-direct.log`, `style-ctest.log`.

## Hand-derived expectations (before implementation, not from a run)

| Vector | Derivation | Expected | Observed |
| --- | --- | --- | --- |
| A1 | `p_diff = 107-100 = 7`, `7 < 5` false and `7 > 10` false -> else; `10000 - 0 >= 10000` and `!stable` -> STABLE; target stays prev | STABLE, target 100, stable=true, no up/down | matches |
| A2 latch | `p_diff = 104-100 = 4 < 5`, adjust enabled; up unlatched -> up=true, since=1000; `1000-1000 = 0 < 8000` | WAITING_UP, target 100, up=true since 1000 | matches |
| A2 fire | `9000-1000 = 8000 >= 8000`; `adjust = floor((1000-950)*1) = 50`; `min(50,500) = 50` | UP, target `100+50 = 150`, up=false | `target=150.000` |
| A3 | `adjust = floor((1000-400)*1) = 600`; `min(600,500) = 500`; target is `cp_cur + adjust`, not clamped | UP, target `100+500 = 600` (exceeds max 500) | `target=600.000` |
| A4 | `p_diff = 120-100 = 20 > 10`; `60000-0 >= 60000`; `mid = (5+10)/2 = 7.5` | DOWN, `target = 100+7.5 = 107.5` | `target=107.500` |
| A5 | `p_diff = 120-40 = 80 > 10`; `target = 40+7.5 = 47.5`, below min | DOWN, target 50 | `target=50.000` |
| A6a | `floor(850-800) = 50`; `max(100-50, 50)` | OVERLOAD, target 50; up/down/stable cleared, stable_since=2000 | matches |
| A6b | `floor(700-800) = -100`, floored at 0; `max(100-0, 50)` | OVERLOAD, target 100 | `target=100.000` |
| A7 | `adjust_enable = !true \|\| false = false`, so both up and down arms are skipped; `10000-0 >= 10000` | STABLE, target prev 100, up cleared, never UP | matches |
| A8 | `50000-40000 = 10000 >= 10000`; exit overrides branch reason; target min | VEHICLE_GONE, target 50, to_inactive=true, exit=false | matches |
| A9 up | `now=1000 < up_since=5000` blocks the delay; no refresh on a non-edge | WAITING_UP, target 100, up=true since 5000 | matches |
| A9 down | `1000 < down_since=5000` blocks the 60 s delay | WAITING_DOWN, target 100, down=true since 5000 | matches |
| Clamps | `add = max(0,3) = 3`; `reduce = 0 < 3 -> 7`; ratio 1.5 and 0 both -> 1.0; `floor(100*1) = 100` | 2<3 UP latch; 4 deadband; 10>7 DOWN latch; target 200 | matches |
| Boundaries | `p_diff == add` and `p_diff == reduce` are both deadband (strict `<` / `>`); `A1-9999` is DEADBAND; `A4-59999` is WAITING_DOWN | strict edges hold | matches |

A10 property: 10000 deterministic ticks with fixed seed, mixing overload
(1270 ticks), BESS-unstable ticks (2487), backwards clocks (1014) and exit
firings (375). Asserted per tick: `next_state.prev_target_kw == target_kw`,
`!(up_trigger && down_trigger)`, finite target, `exit_trigger` equals
`cp <= 1.0 && !to_inactive`, `to_inactive` implies `cp <= 1.0`,
`target == min_limit_kw` and reason VEHICLE_GONE, and VEHICLE_GONE only when
`to_inactive`. 0 violations.

## Guards (A12)

| Guard | rc | Final line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `/tmp/p5-03c-ev-active-verify/guard-*.log`.

## Mutations (A11)

Each mutation was applied to the committed implementation, built, run red,
then restored with `git checkout -- cmd/iems/iems_ev_active.c`, rebuilt and
run green.

| # | Mutation | Expected red | Observed red | Red rc | Restored |
| --- | --- | --- | --- | --- | --- |
| a | delete the up-adjust `min(adjust, max_limit_kw)` clamp | A3 | `test_a3_up_adjust_clamped_not_target` | 1 | 12/12 green, rc=0 |
| b | down midpoint `(add+reduce)/2` -> `add` | A4 | `test_a4_down_midpoint` | 1 | 12/12 green, rc=0 |
| c | delete the overload `max(overload_adjust, 0)` floor | A6 | `test_a6_overload` | 1 | 12/12 green, rc=0 |
| d | exit condition ignores `exit_delay_ms` | A8 | `test_a8_vehicle_gone` | 1 | 12/12 green, rc=0 |
| e | `adjust_enable` forced true | A7 | `test_a7_adjust_disabled` | 1 | 12/12 green, rc=0 |
| f | up delay drops the `now >= up_since` guard | A9 | `test_a9_clock_backwards` | 1 | 12/12 green, rc=0 |

Raw logs: `/tmp/p5-03c-ev-active-verify/mutation-{a-up-clamp,b-down-mid,
c-overload-clamp,d-exit-delay,e-adjust-enable,f-clock-guard}.log`.

## Deviations, choices and residuals

- BAD_CONFIG returns `target_kw=0`, `to_inactive=false`, `reason=DEADBAND`
  and `next_state` equal to the input state. The ticket pins only
  status/reason for BAD_CONFIG; the rest follows `iems_ev_trigger` and is
  written in the header so callers keep their own state.
- Input samples (cp, grid, max grid) are rejected when non-finite, because the
  target-finite invariant cannot hold otherwise; this matches the EV trigger
  and overload evaluators. v3 reads live values without a check. Added in the
  2026-11-28 fix round below.
- v3 fact preserved, not "fixed": the UP target is not clamped to
  `max_limit_kw` (A3 gives 600 with max 500), and the DOWN target is clamped
  only below the min.
- On the tick that emits VEHICLE_GONE, a down latch set by the branch that
  ran that tick remains set in `next_state`; v3's exit arm does not clear
  `Down_TriggerFlag` either. `up && down` mutual exclusion still holds.
- v3's uint32 clock wrap is not migrated (ticket rule 8): backwards clocks
  are guarded by `now >= since`.
- Diff is 863 added source/test lines (header 136, implementation 144,
  tests 579, CMake 4), above the ticket's `<450` expectation; the ten vector
  groups, property test and per-tick logging account for the test size, and
  no gate enforces the number.
- This file replaces the tracked EV-trigger `verify.md` inherited from
  `a54119e3`, as the task requires this slice's evidence at the worktree
  root; the trigger evidence remains in git history.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN,
  v3 trace parity, and any coordinator/app wiring.
- AGENTS.md 独立预期: the derivations above were written before the green
  implementation; the verifier should still independently derive at least one
  value (A2 150, A3 600, A5 50 or A6 50/100) from the ticket and v3.

## Fix round 2026-11-28: finite input samples

The ticket's target-finite invariant was not enforced: non-finite cp/grid/
max_grid samples were accepted, and a NaN cp returned the previous target
(status OK). Added `input_finite`, mirroring `iems_ev_trigger` and
`iems_ev_overload`; rule 1 and A10b now require BAD_CONFIG. Red first:

```
BAD-cp-nan -> status=0 target=77.000 inactive=0 reason=0 | expected BAD_CONFIG
[  FAILED  ] test_bad_config
```

Green:

```
BAD-cp-nan -> status=1 target=0.000 inactive=0 reason=0 next_prev=77.000
BAD-maxgrid-inf -> status=1 target=0.000 inactive=0 reason=0 next_prev=77.000
property: 10000 ticks ... 0 violations
[  PASSED  ] 12 test(s).
```

Mutation (drop `input_finite`) red on `test_bad_config`, restored 12/12 rc=0.
Five guards on the fixed tree: all rc=0. Logs under
`/tmp/p5-03c-ev-active-verify/fix-input-*.log` and `mutation-g.log`.

## Post-interrogation fix 2026-11-28: overflow and overload-exit parity

Interrogation confirmed one invariant breach and one v3 parity miss:

1. [High, invariant] Finite inputs can overflow the target arithmetic to
   +/-inf (1e308 - -1e308, 1e308 + 1e308, or (-1e308 - 1e308) * ratio), and
   the tick returned OK with target inf and a poisoned next_state. The ticket
   requires BAD_CONFIG with the input state unchanged. Red first:
   `BAD-overflow-up -> status=0 target=inf ... next_prev=inf`. Added an
   `isfinite(target)` guard before the write-back; all three overflow vectors
   now return BAD_CONFIG and preserve the state.
2. [Parity] v3's overload arm `break` at strategy_chargingpile.c:719 exits the
   switch before the exit block, so an overload tick neither starts nor fires
   the vehicle-gone latch. EdgeC ran the exit check on overload ticks. Red
   first: `A6-exit-overload ... inactive=1 reason=7`; now reason OVERLOAD,
   inactive 0, exit latch unchanged, and the next non-overload tick fires it.

The property oracle was updated to the v3 ordering (overload ticks must be
OVERLOAD, to_inactive false, exit state unchanged) and now asserts per-reason
counts (DEADBAND/STABLE/UP/DOWN) plus at least one rollback-guard tick.

Mutations (red, restored 13/13):

```
h_drop_overflow_check  FAILED test_bad_config
i_exit_on_overload     FAILED test_a6_overload_skips_exit, test_property_10k
```

Green property: 10000 ticks, overload=1270, exits=339, reasons
DEADBAND=1292 OVERLOAD=1270 UP=18 WAITING_UP=655 DOWN=43 WAITING_DOWN=5511
STABLE=872 VEHICLE_GONE=339, 0 violations. Ticket rules 6/8, the invariants
and the A6/A10b/A11 vectors were corrected. Logs under
`/tmp/p5-03c-ev-active-verify/fix-overflow-*.log` and `mutation2-*.log`.
