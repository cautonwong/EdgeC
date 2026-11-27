# P5-03c BESS-cycle verify: one-tick expansion composition

Unit goal: add the pure module `iems_bess_cycle` with one caller-owned-state
step that composes the migrated activation state machine with the migrated
ramp and 10-slot window, ported from v3
`src/ems/strategy/strategy_chargingpile.c:403-497`. No IO, tags,
`EXPANSION_STATUS`/`EXPANSION_POWER` writes, PCS dispatch, allocation or
globals.

Blast radius: `cmd/iems/iems_bess_cycle.{h,c}`,
`tests/test_iems_bess_cycle.c`, and the two CMake registrations.
`iems_bess_expansion_state.{h,c}` and `iems_bess_expansion_power.{h,c}` are
untouched. Diff from the base: 644 insertions, 5 files, 0 deletions
(implementation and header 157 lines, tests 483 lines, CMake 4 lines).

Base: `integration-night-2026-11-27` tip `0e31a5c7`. Branch
`worktree-P5-03c-bess-cycle`.

## Commits

- Red: `19a0ef7c` (final header, stub returning BAD_CONFIG, A1-A6 tests,
  CMake registrations; 6 of 6 test functions fail).
- Green: `27e93437` (`iems_bess_cycle.c` implementation; 6 of 6 pass).

## Expected values derived from the spec, not the implementation

### A1 active tick hand calculation

State: activation pre-set active, mode and pending mode IDLE, trigger and
timers 0; ramp and overload all zero. Input: enable true, target 10, end 5,
grid 8, pcs 0, stable false, cfg_target 10, max_load 15, discharge_max 100,
now_ms 1000, now_s 1000.

Activation: pcs 0 gives raw mode IDLE, pending mode already IDLE so no timer
reset. `switch_active` is true, so the exit arm runs: grid 8 < end 5 is
false, trigger stays false. Result active, mode IDLE, activation state
unchanged.

Ramp: cfg 10, lim 15, so `lim > cfg` and ratio = (15 - 10) / 15 = 1/3 < 0.5,
change enabled. eff = 10; |10 - 0| > 0.1 so base becomes 10; stable false
pins current = 10 / 2 = 5. Target 5.

Window: M = 5 + 3 = 8. State is zero, grid 8, now_s 1000. Entry holds because
`8 != arr[0] = 0` and `1000 - 0 > 10`; the timeout overwrites all ten slots
with 8 ahead of the diff check. cnt 0 -> 1, arr[1] = 8, arr_max = 8. The scan
counts all ten slots in cnt_max because 8 > max_kw 0. Anti-exceed is off.
`arr[cnt] = 8 > M = 8` is false; `cnt_max >= 3` enters the adjustment
branch: time_new = 1000; the filter does not rewrite pout because
`grid 8 <= target 5` is false; pcs = arr_max - target + pout = 8 - 5 + 0 = 3;
max = 8; anti-exceed becomes true. Power = max(3, 0) = 3.

Next state: ramp (current 5, base 10); overload cnt 1, arr[0..9] = 8,
max 8, pcs 3, anti true, time_new 1000, pcs_output_last 0, delay 0,
anti_reflux 0; activation unchanged from the input.

### A5 entry tick hand calculation

State all zero. Input: enable true, target 10, end 5, grid 10, pcs 0, stable
false, cfg_target 10, max_load 15, discharge_max 100, now_s 1000.

Tick 1, now_ms 0: raw mode IDLE equals pending mode, so no mode timer write.
Inactive, `|grid| = 10 >= target 10` and mode IDLE is not CHARGING, so the
trigger latches at 0; `0 - 0 < 2000` keeps it inactive. Power 0, ramp and
overload stay byte-identical to the input.

Tick 2, now_ms 2000, state from tick 1: trigger is true and
`2000 - 0 >= 2000` activates, clears trigger, and the same call falls into the
active branch. Ramp as in A1 gives target 5. Window M = 8, grid 10: the
timeout overwrites all slots with 10, cnt becomes 1, arr_max 10, cnt_max 10.
`arr[1] = 10 > 8` takes the over-target branch: pcs = 10 - 5 + 0 = 5, max 10,
anti-exceed true. Power = max(5, 0) = 5.

### A2, A3, A4

- A2: a grid 0 tick is inactive, power 0, and ramp/overload compare equal
  byte-for-byte to the input. A grid 10 sample at now_ms 0 latches the
  trigger; the same sample at now_ms 2000 activates.
- A3: enable false zeroes the activation state (v3:415-420) and leaves
  ramp/overload byte-identical, because v3:484 computes power only on the
  active path. Output power 0, active false, mode IDLE.
- A4: NaN grid, infinite pcs, negative-infinite cfg_target and now_s -1 are
  BAD_CONFIG. NULL state, input and output are BAD_CONFIG. With a non-NULL
  state the out scalars are zero and `next_state` compares byte-equal to the
  input state; with a NULL state the whole out is zero.

## Build and focused tests

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
rc=0
-- Build files have been written to: /tmp/iems-p5-03c-bess-cycle/wt/build
$ cmake --build build --target test_iems_bess_cycle -j"$(nproc)"
build_rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_bess_cycle' --output-on-failure
1/1 Test #180: test_iems_bess_cycle .............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
ctest_rc=0
$ ./build/tests/test_iems_bess_cycle
[==========] tests: Running 6 test(s).
[ RUN      ] test_a1_active_tick
A1 activation=active target=5 M=8 pcs=3 power=3 err=0
[       OK ] test_a1_active_tick
[ RUN      ] test_a2_inactive_preserves_power_state
A2 tick1 active=0 power=0
A2 tick3 active=1 mode=0 power=5
[       OK ] test_a2_inactive_preserves_power_state
[ RUN      ] test_a3_disabled_clears_activation_only
A3 active=0 power=0
[       OK ] test_a3_disabled_clears_activation_only
[ RUN      ] test_a4_bad_config
[       OK ] test_a4_bad_config
[ RUN      ] test_a5_activation_and_power_same_tick
A5 tick1 active=0 power=0
A5 tick2 active=1 activation=active target=5 M=8 pcs=5 power=5 err=0
[       OK ] test_a5_activation_and_power_same_tick
[ RUN      ] test_a6_reference_property
[       OK ] test_a6_reference_property
[==========] tests: 6 test(s) run.
[  PASSED  ] 6 test(s).
```

A6 runs 10,000 deterministic random groups from an xorshift seed. The
reference calls activation, target and overload directly, with
`M = target + 3`, filter 1, pcs_min 0 and `max(pcs, 0)`, and applies the same
validation. The loop compares the whole out byte-for-byte, the OK/BAD_CONFIG
status, `power >= 0`, `out.active == next_state.activation.active`, the
inactive pass-through of ramp/overload, and determinism on a second call.
Injected bad inputs (NaN grid, infinite pcs, NaN target, negative-infinite
max_load, now_s -1) and NULL state/input cases are included.

Red before green, stub returning BAD_CONFIG:

```
1/1 Test #180: test_iems_bess_cycle .............***Failed
[  FAILED  ] test_a1_active_tick
[  FAILED  ] test_a2_inactive_preserves_power_state
[  FAILED  ] test_a3_disabled_clears_activation_only
[  FAILED  ] test_a4_bad_config
[  FAILED  ] test_a5_activation_and_power_same_tick
[  FAILED  ] test_a6_reference_property
6 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
ctest_rc=8
```

Logs: `/tmp/p5-03c-bess-cycle-verify/red.log`, `green.log`,
`test-output.log`, `build-red.log`, `build-green.log`, `configure.log`.

## Mutations (A7)

Each mutation is applied to the green implementation, the focused test is
rebuilt and run, then the source is restored with `git checkout` and the
green run repeats. All four builds succeeded, all four mutated runs were red,
and the restore run was green (`build_rc=0 ctest_rc=0`). Logs:
`/tmp/p5-03c-bess-cycle-verify/mutation-a.log` through `mutation-d.log`,
restore in `mutation-restore.log`.

| # | mutation | red test(s) | build / ctest rc |
| --- | --- | --- | --- |
| a | active tick skips the power steps (`if (true)`) | A1, A2, A5, A6 | 0 / 8 |
| b | inactive tick also runs ramp/window (`!active && false`) | A2, A3, A5, A6 | 0 / 8 |
| c | BAD_CONFIG leaves `out` uncleared (drop the memset) | A2, A3, A4, A6 | 0 / 8 |
| d | power runs before activation (gate on the pre-state) | A3, A6 | 0 / 8 |

Mutation (d) needs a note. The ticket names A1 as the red witness, but A1's
input state is already active and the pre-run power step is idempotent on
that vector: the active branch recomputes the same target 5, M 8, pcs 3, so
the result is unchanged. The order change is observable when the pre-state
and post-activation decisions differ. A3 is the direct witness because
enable false deactivates in the same tick and the mutant leaks the power it
computed from the pre-state; A6 hits the same shape on random disable and
exit ticks. The mutation is kept as the A7(d) guard with the corrected red
set.

## Guards (A8)

All six commands from the ticket acceptance list, run from the worktree root
after the mutation restore:

| command | rc | first line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `[ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `[STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `[ALLOC_NULL_GUARD] No violations.` |
| `check_component_boundary.py --root .` | 0 | `[COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `[PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_open_closed_plugins.py --root .` | 0 | `[OCP_PLUGIN_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |

Logs: `/tmp/p5-03c-bess-cycle-verify/guard-*.log`.

## Deviations and residuals

- The active branch delegates to the already-migrated
  `iems_bess_expansion_power_step`, which is exactly target step, window with
  `M = target + 3`, filter 1, pcs_min 0 and `max(pcs, 0)`. The A6 reference
  calls target and overload directly, so the composition is checked against
  the three-step shape the ticket names.
- BAD_CONFIG byte-identity is implemented with whole-struct `memcpy` from the
  input state after zeroing `out`, and checked with `memcmp` in A2, A3, A4
  and A6.
- Ticket A7(d) expected A1 red; the actual red set is A3 and A6, see the
  mutation note. This follows from v3:484, which is the A3 rule itself.
- The diff is 644 lines including 483 test lines, above the ticket's
  expected 350. The extra size is the exact-state A1-A5 assertions and the
  full A6 reference plus generators; no scope beyond the ticket was added.
- No full ctest, gates, ASAN, TSAN or hardware run, and no push, per the
  ticket.
- Out of scope and untouched: IO and tags, `EXPANSION_STATUS` and
  `EXPANSION_POWER` writes, PCS dispatch, `pile_power_stable` computation,
  app runtime wiring, and the two migrated submodules.
