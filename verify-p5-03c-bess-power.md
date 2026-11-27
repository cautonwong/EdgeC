# P5-03c BESS-power verify: pure ramp and 10-slot window steps

Unit goal: add the pure module `iems_bess_expansion_power` with two
caller-owned-state steps and one active-gated composition, ported from v3
`strategy_chargingpile.c` `GetControlTargetValue` (:85-145), `overload_check`
(:146-290) and `BessHandler` (:484-490). No IO, tags, activation state
machine, allocation or globals.

Blast radius: `cmd/iems/iems_bess_expansion_power.{h,c}`,
`tests/test_iems_bess_expansion_power.c`, and the two CMake registrations.
`iems_bess_expansion_state.{h,c}` is untouched and its
`iems_bess_expansion_status_t` is reused.

Base: `integration-night-2026-11-27` tip `82112d97`. Branch
`worktree-P5-03c-bess-power`.

## Commits

- Red: `3c967b72` (final header, stub returning BAD_CONFIG, A1-A13 tests,
  CMake registrations; 13 of 14 test functions fail).
- Green: `17bfd366` (implementation; 14 of 14 pass).
- Evidence: the commit carrying this file and the A11(d) mutation guard.

## Expected values derived from the spec, not the implementation

Constants from v3 `strategy_chargingpile.c:7-12`: MIN_TARGET_POWER 3.0,
INITIAL_PERCENT 0.5, STEP_PERCENT 0.05, MIN_STEP_SIZE 0.5, ramp dead zone
0.1, window 10, timeout 10 s, anti-reflux 6. Window defaults for A4-A11:
M = 13, filter = 1, pcs_max = 100, pcs_min = 0, target = 10.

### A1 ramp ratio and fixed branch

`ratio = (lim - cfg) / lim` only when `lim > cfg`; change when `ratio < 0.5`
strictly; fixed output is `min(cfg, lim)` with base untouched.

| case | cfg | lim | ratio | change | eff | next (current, base) | out | error |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| a | 10 | 100 | 90/100 = 0.9 | no | 10 | (10, 0) | 10 | false |
| b | 10 | 20 | 10/20 = 0.5, not below | no | 10 | (10, 0) | 10 | false |
| c | 10 | 19.9 | 9.9/19.9 = 0.497487 | yes | 10 | (5, 10) | 5 | false |
| d | 10 | 6 | else arm, 1 | no | 10 | (6, 0) | 6 | true |
| e | 2 | 10 | 8/10 = 0.8 | no | 3 unused | (2, 0) | 2 | false |
| f | -5 -> 0 | 10 | 10/10 = 1 | no | 3 | (0, 0) | 0 | false |
| g | 0 | 0 | else arm, 1 | no | 3 | (0, 0) | 0 | true |

A1(c): base becomes 10 on the change path, unstable tick pins 10/2 = 5.
A1(e): the fixed branch does not apply MIN_TARGET_POWER, so 2 is returned.
A1(a) also shows the spec invariant `current <= max(base, 0)` is false on the
fixed branch, see Deviations.

### A3 ramp steps, clamp, dead zone, target switch

| case | prev (current, base) | cfg | lim | eff | step | result |
| --- | --- | --- | --- | --- | --- | --- |
| a | (5, 10) | 10 | 15 | 10 | max(0.5, 0.5) = 0.5 | 5 < 9.9 -> 5.5 |
| b | (9.6, 10) | 10 | 15 | 10 | 0.5 | 9.6 + 0.5 = 10.1 -> clamp 10 |
| c | (9.9, 10) | 10 | 15 | 10 | 0.5 | 9.9 < 9.9 false -> 9.9 |
| d | (20, 40) | 40 | 50 | 40 | max(2.0, 0.5) = 2.0 | 20 < 39.9 -> 22 |
| e | (9.5, 10) | 20 | 30 | 20 | max(1.0, 0.5) = 1.0 | base 20, 9.5 < 19.9 -> 10.5 |
| f | (9.5, 10) | 20 | 30 | 20 | unstable | base 20, output 10.0 |
| g | (10, 10) | 10 | 100 | 10 | none | ratio 0.9 -> fixed 10, state unchanged |

A3(d): ratio = 10/50 = 0.2, so change is enabled; base stays 40 because
|40 - 40| is not above 0.1.

### A4 first window call, whole-window overwrite, end clamps

(a) grid 8, pout 0, now 1000. `1000 - 0 > 10` enters and overwrites all ten
slots with 8. cnt 0 -> 1, arr[1] = 8, arr_max = 8. max_kw is 0 on entry, so
all ten slots count in cnt_max. anti is false. `8 > 13` is false, and the
else-if runs because cnt_max >= 3. Filter: pout 0 is inside
`0 +/- 1` and grid 8 <= 10, so the local pout stays 0. pcs = 8 - 10 + 0 = -2.
max = 8. End clamp: -2 < 0 takes max(-2, pcs_min 0) = 0. Next state stores
pcs 0, not -2, because v3 clamps the static itself.

(b) grid 120, pout 20, now 1000. All slots 120, cnt 1, arr_max 120.
`arr[1] = 120 > 13` takes the over-target branch: pcs = 120 - 10 + 20 = 130,
max = 120, anti = true. End clamp: min(130, 100) = 100, and the state stores
100.

### A8 anti-reflux refresh

Precondition from A7(b): cnt 2, arr all 12, max 14, pcs 24, anti false,
reflux 2, last 20, tn 1002.

| now | delta from tn | entry reason | reflux | result |
| --- | --- | --- | --- | --- |
| 1013 | 11 > 10 | timeout | 2 -> 3, below 6 | early return 24; tn stays 1002 |
| 1014 | 12 > 10 | timeout | 3 -> 4 | early return 24 |
| 1015 | 13 > 10 | timeout | 4 -> 5 | early return 24 |
| 1016 | 14 > 10 | timeout | 5 -> 6, not below 6 -> clear | cnt 6, arr all 12, max 12, pcs = 12 - 10 + 20 = 22, anti true, tn 1016 |

The filter does not rewrite pout at 1016: `20 < 25` is true but
`20 > 23` is false. This is the 5th forced entry counting the armed one, so
v3's "refresh 6 points" comment is off by one; the module comment says 5.

### A10 flag reset, with and without timeout

Precondition: cnt 4, arr all 99, pcs 50, max 40, anti true, reflux 3,
delay 7, last 7.

(a) now 1001, tn 1000: reset zeroes arr, cnt, max, pcs, anti and reflux;
delay 7, last 7 and tn 1000 are kept. Top clamp leaves pcs 0. The gate sees
`8 != arr[0] = 0`. `1001 - 1000 > 10` is false, so no overwrite. The diff
branch sets tn 1001 and delay 0. cnt 1, arr[1] = 8, arr_max 8. The scan
gives cnt_max 1 (only slot 1 is 8 > max_kw 0), cnt_min 0. anti is false,
reflux is 0. `arr[1] = 8 > 13` false, the else-if needs cnt_max >= 3 or
cnt_min == 10 or timeout, all false, so no branch runs. max stays 0 and
pcs stays 0. last becomes 0. arr[0] = 0 proves the reset cleared the old
slot. Spec A10(a) lists max 8, but v3 assigns max only inside the two target
branches, and this call takes neither, so the test asserts 0; see
Deviations.

(b) now 1000, tn 900: reset runs, then `100 > 10` overwrites all slots with
8 before the diff check. The diff `8 != arr[0] = 8` is therefore false and
delay 7 survives. cnt 1, arr_max 8, cnt_max 10 (all slots 8 > 0), the
else-if runs, tn becomes 1000, filter keeps pout 0, pcs = 8 - 10 + 0 = -2,
max 8, end clamp floors -2 to 0. delay is still 7.

## Build and focused tests

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
rc=0
$ cmake --build build --target test_iems_bess_expansion_power -j"$(nproc)"
rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_bess_expansion_power' --output-on-failure
1/1 Test #175: test_iems_bess_expansion_power ... Passed
100% tests passed, 0 tests failed out of 1
ctest_rc=0
$ ./build/tests/test_iems_bess_expansion_power
[==========] tests: 14 test(s) run.
[  PASSED  ] 14 test(s).
```

The 14 test functions are A1, A2, A3, A4, A5, A6, A7, A8, A9, A10, A11,
A12, the BAD_CONFIG contract, and A13 (10k random cases). A13 compares every
tick with an independent reference written from the ticket and also checks
determinism, `cnt` range, `arr[cnt] == grid`, and the window clamp.

Red before green (stub returning BAD_CONFIG; the BAD_CONFIG contract passed by
construction, so 13 of 14 failed):

```
ctest_rc=8
13 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
```

The red log is `/tmp/p5-03c-bess-power-verify/red.log`.

Build warnings in the two new files: none. The only warning in the full log is
the pre-existing third-party open62541 `unused parameter 'lock'`.

## Mutations (A14)

Each mutation is applied to the green implementation, the focused test is
rebuilt and run, then the source is restored and the green run repeats. All
12 builds succeeded, all 12 mutated runs were red, and the restore run was
green (`build=0 test=0`). Logs are
`/tmp/p5-03c-bess-power-verify/mutation-M<N>.log`, summary in
`mutation-summary.txt`.

| # | mutation | red test(s) | build / test rc |
| --- | --- | --- | --- |
| M1 | drop `grid != arr[cnt]` from the gate | A9, A10, A11, A13 | 0 / 4 |
| M2 | timeout `> 10` -> `>= 10` | A5, A13 | 0 / 2 |
| M3 | `arr[cnt] > target_max` -> `>=` | A11(d), A13 | 0 / 2 |
| M4 | anti-reflux `< 6` -> `< 5` | A8, A13 | 0 / 2 |
| M5 | anti-exceed clear arms reflux at 0 | A7, A11, A13 | 0 / 3 |
| M6 | ramp `ratio < 0.5` -> `<=` | A1, A13 | 0 / 2 |
| M7 | ramp `current < base - 0.1` -> `<=` | A3 | 0 / 1 |
| M8 | drop `+ pcs_output` from the target formula | A6, A8, A11, A13 | 0 / 4 |
| M9 | drop the positive end clamp | A4, A13 | 0 / 2 |
| M10 | reset also clears `delay_cnt` | A10, A13 | 0 / 2 |
| M11 | move the timeout overwrite after the diff check | A10, A13 | 0 / 2 |
| M12 | unstable factor 0.5 -> 0.4 | A1, A2, A3, A12, A13 | 0 / 5 |

M3 needs a note. The ticket names A11(a), but A11(a) returns at the
anti-reflux arm before the over-target branch, so the `>=` mutation cannot
change it. A11(d) was added with grid == target_max, no early return and
arr_max == target_max, where the strict `>` arm skips the branch (max stays
10, anti false, pcs 0) and the mutation returns 3 with anti true.

## Guards (A15)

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

Logs: `/tmp/p5-03c-bess-power-verify/guard-check_*.log`.

## Deviations and residuals

Ticket deviations, implemented and recorded:

1. `now_s` is one caller-supplied value per call; v3 calls `time(NULL)` two or
   three times inside one call, so a tick could straddle a second boundary.
   Window semantics are unchanged.
2. `delay_cnt` stays in the state for field-level compatibility but never
   changes. v3's `delay_cnt++` / `>= 10` reset (:266-276) is unreachable: the
   diff branch clears it, the timeout path always sets `time_new` through the
   adjustment branch, and an armed anti-exceed entry returns at the
   anti-reflux arm before the delay block. A10 asserts both the preserved
   value and the unreachable diff path.
3. The `flag == 1` reset arm is implemented from v3:158-169 and tested
   directly (A10a/A10b); v3's only call site passes 0, so the composition
   passes false.
4. The timeout whole-window overwrite stays ahead of the diff check. The
   module comment says the refresh lands on the 5th forced entry; v3's
   comment at :228 says 6 points and is off by one.
5. Dropped without behavior change: `cnt_range`, the redundant
   `cnt_min == WINDOW_SIZE && arr_max < TargetValue` clause, and the
   duplicated unstable assignment in the ramp's base-change block.
6. `pcu_target_power` is a `double` here; v3 truncates it to `uint16`
   (:405-407).
7. Product questions are kept as v3 behavior and recorded, not fixed:
   the ratio/change_en margin, MIN_TARGET only on the change path, base
   exceeding the configured target, and the ramp never lowering its output.

Spec corrections found while writing the expectations (v3 is the tie-breaker):

- A10(a) lists `max=8` after the reset call. v3 assigns `max` only in the two
  target branches (:245, :259); this call takes neither, so the test and the
  module keep 0. The A10(a) vector appears copied from A4(a), where the
  else-if branch legitimately sets max 8.
- Invariant 3 bounds `current_output_kw` by `max(base, 0)`. The fixed branch
  returns `min(cfg, lim)` and leaves base untouched, so A1(a) yields current
  10 with base 0. A13 therefore asserts only `output >= 0` plus reference
  equality, and draws ramp states from the non-negative reachable domain.
- M3 names A11(a), which returns before the branch; A11(d) is the direct
  guard, see the mutation section.

Residuals and skipped checks:

- No full ctest, no gates, no ASAN, per the ticket.
- No IO, tag, `EXPANSION_STATUS`/`EXPANSION_POWER`, PCS dispatch or
  `pile_power_stable` computation; those stay with the caller and later
  assembly slices.
- `pcs_output_last_kw` is not tracked on closed-gate ticks, as v3:278, so
  the anti-reflux equality arm can compare a stale value. Recorded, not
  changed.
- The reset arm is unreachable from the v3 call site; it is supported and
  tested but the example composition never passes true.
- No hardware or live gateway run was needed or attempted; the deliverable is
  pure functions.
