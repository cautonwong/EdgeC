# P5-03c-ev-alloc-avg verify: pure weighted-average EV weight and first pass

Unit goal: add the pure weighted-average arm of the v3 EV allocation
(`calculate_weight` + `avg_assignPower`) as one function that outputs every
pile's weight, its first-pass assignment, the unspent remainder and an explicit
`no_weight` flag. No base reuse, no second pass, no strategy selection, no IO,
no device writes.

Blast radius: `cmd/iems/iems_ev_alloc_avg.{h,c}`,
`tests/test_iems_ev_alloc_avg.c`, and the two CMake registrations. No existing
module is touched.

Base: `cd114148` (`integration-night-2026-11-27`). Branch
`worktree-P5-03c-ev-alloc-avg`. Worktree
`/tmp/iems-p5-03c-ev-alloc-avg/wt`. This file replaces the inherited root
`verify.md` from the previous P5-03c slice, matching the per-slice convention.

## Commits

- Red: `ae452263215466ff71f87af1f28b34d88b338676` (contract header, rejecting
  stub, A1-A7 tests with the 10k property oracle, both CMake registrations).
- Green: `cd3bd0caa0bf23a44d264c01317ad9888ac9ac1e` (implementation only; test
  target goes 9/9 pass).
- Evidence v1: `8bccb0177311e40e8fe4c191112605c2cd81faee` (this file's first
  version plus a whitespace-only `clang-format` pass; green rerun unchanged).
- Rule-7 correction red: `62f4ae6de28f0f38b72243d0d955f10e6b6b42fe` (contract
  line plus two A6 negative-duration cases; A6 red, 8/9 functions pass).
- Rule-7 correction green: `5b380165ab3c69d9b5ff3a420f81c7215c4659a9`
  (negative `charge_time_a_s`/`charge_time_b_s` is BAD_CONFIG; 9/9 pass).
- Evidence v2: this file's update (the commit that carries it).

## Expected values derived from the spec, not the implementation

Rule 2 (weight), for a valid && !offline pile with real_power > 0:

```
avg_demand = total_need / charging_count
avg_rated  = sum(rated over valid && !offline) / charging_count
all_time   = sum(time_a + time_b over valid piles, offline included)
start      = all_time > 0 ? self_time / all_time : 1
util       = rated > 0 ? min(1, need / rated) : 0
weight     = 1 + (avg_demand > 0 ? 2*need/avg_demand : 0)
               + (avg_rated  > 0 ? 0.8*rated/avg_rated : 0)
               + 1.5*start + 2.5*util
```

Rule 4: `power_remain = max(limit - offline_total, 0)`, assigned is
`min(power_remain * weight / total_weight, need)`, and `power_remain` does not
decrement. Rule 6: `remaining = max(limit - offline_total - sum(assigned), 0)`.

### A1

piles: (need 10, rated 20, real 5, time 10) and (need 30, rated 40, real 5,
time 30); limit 100, offline 0, total_need 40.

```
charging_count = 2, avg_demand = 40/2 = 20, avg_rated = (20+40)/2 = 30
all_time = 10 + 30 = 40
w0 = 1 + 2*10/20 + 0.8*20/30 + 1.5*(10/40) + 2.5*min(1,10/20)
   = 1 + 1 + 8/15 + 3/8 + 5/4 = 499/120 = 4.158333333...
w1 = 1 + 2*30/20 + 0.8*40/30 + 1.5*(30/40) + 2.5*min(1,30/40)
   = 1 + 3 + 16/15 + 9/8 + 15/8 = 121/15 = 8.066666666...
total_weight = 499/120 + 968/120 = 1467/120 = 12.225
assigned0 = min(100*(499/120)/(1467/120), 10) = min(34.01499..., 10) = 10
assigned1 = min(100*(968/120)/(1467/120), 30) = min(65.98500..., 30) = 30
remaining = 100 - 0 - 40 = 60
```

### A1b (power_remain does not decrement)

same piles with pile1 need 80 and total_need 90.

```
avg_demand = 90/2 = 45, avg_rated = 30, all_time = 40
w0 = 1 + 20/45 + 16/30 + 3/8 + 5/4
   = 1 + 4/9 + 8/15 + 3/8 + 5/4 = 1297/360 = 3.602777777...
w1 = 1 + 160/45 + 32/30 + 9/8 + 5/2
   = 1 + 32/9 + 16/15 + 9/8 + 5/2 = 3329/360 = 9.247222222...
total_weight = 4626/360 = 12.85
assigned0 = min(100*(1297/360)/(4626/360), 10) = min(28.0372..., 10) = 10
assigned1 = min(100*(3329/360)/(4626/360), 80) = 166450/2313
          = 71.962818849... (< 80, so the fixed remain is observable)
remaining = 100 - 10 - 71.962818849... = 41720/2313 = 18.037181150...
```

The ticket rounds assigned1 to 71.96 and remaining to 18.04; the test asserts
the exact fractions with 1e-9 tolerance. A decrementing power_remain starts
with pile1 (higher weight): assigned1 stays 71.962819, power_remain becomes
28.037181, assigned0 falls to 7.860835, and the ticket's 64.76 variant is what
an ascending traversal would produce. Either way the mutant is red.

### A5 (all_time includes valid offline piles)

piles A1 plus a valid offline pile (time 100, real 0); total_need 40, limit
100, offline_total 0. `charging_count` stays 2 and the offline pile's weight
is 0, but `all_time = 10 + 30 + 100 = 140`.

```
w0 = 1 + 1 + 8/15 + 1.5*(10/140) + 1.25
   = 1 + 1 + 8/15 + 3/28 + 5/4 = 817/210 = 3.890476190...
w1 = 1 + 3 + 16/15 + 1.5*(30/140) + 1.875
   = 1 + 3 + 16/15 + 9/28 + 15/8 = 6101/840 = 7.263095238...
```

Excluding the offline pile from the denominator would give all_time 40 and
w0 = 4.158333, which A5 catches.

Independent check: the property oracle in the test recomputes every factor
from the same rule text with a selection sort and a different expression
grouping; it shares no helper with the implementation.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON                        # rc=0
```

Red run (rejecting stub, before the implementation):

```
$ cmake --build build --target test_iems_ev_alloc_avg -j$(nproc)   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_alloc_avg' --output-on-failure                # rc=8
[==========] tests: 9 test(s) run.
[  PASSED  ] 0 test(s).
[  FAILED  ] ... all nine ...
0% tests passed, 1 tests failed out of 1
```

Raw logs: `/tmp/p5-03c-ev-alloc-avg-verify/red-build.log`,
`/tmp/p5-03c-ev-alloc-avg-verify/red-ctest.log`.

Green run (ticket acceptance command, after the implementation and again after
the whitespace-only format pass):

```
$ cmake --build build --target test_iems_ev_alloc_avg -j$(nproc)   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_alloc_avg' --output-on-failure                # rc=0
1/1 Test #158: test_iems_ev_alloc_avg ...........   Passed    0.03 sec
100% tests passed, 0 tests failed out of 1
Total Test time (real) =   0.04 sec
```

Direct binary at the green commit (9/9 functions, key lines; every weight
factor is printed):

```
A1 factors: charging_count=2 avg_demand=20 avg_rated=30 all_time=40
  A1[0] demand=1.0000 capacity=0.5333 start=0.2500(0.3750) util=0.5000(1.2500) weight=4.1583
  A1[1] demand=3.0000 capacity=1.0667 start=0.7500(1.1250) util=0.7500(1.8750) weight=8.0667
  status=0 no_weight=0 remaining=60.000000
  weight[0]=4.158333 assigned[0]=10.000000
  weight[1]=8.066667 assigned[1]=30.000000
A1b factors: charging_count=2 avg_demand=45 avg_rated=30 all_time=40
  A1b[0] demand=0.4444 capacity=0.5333 start=0.2500(0.3750) util=0.5000(1.2500) weight=3.6028
  A1b[1] demand=3.5556 capacity=1.0667 start=0.7500(1.1250) util=1.0000(2.5000) weight=9.2472
  status=0 no_weight=0 remaining=18.037181
  weight[0]=3.602778 assigned[0]=10.000000
  weight[1]=9.247222 assigned[1]=71.962819
A2 weight[0]=0.000000 assigned[0]=0.000000 (real_power 0)
A3 status=0 no_weight=1 remaining=75.000000 (limit 100, offline 25)
A4 weight[0]=4.500000 assigned[0]=10.000000 (rated 0 -> util 0, all_time 0 -> start 1)
A5 weight[0]=3.890476 weight[1]=7.263095 weight[2]=0.000000 remaining=60.000000
A7 property cases=10000 failing_cases=0 failures=0
[  PASSED  ] 9 test(s).
```

Rule-7 correction (2026-11-28): a negative `charge_time_a_s` or
`charge_time_b_s` is BAD_CONFIG. Red-first with the two new A6 cases and the
implementation unchanged:

```
$ cmake --build build --target test_iems_ev_alloc_avg -j$(nproc)   # rc=0
$ ./build/tests/test_iems_ev_alloc_avg                              # rc=1
A6 time_a negative
[  ERROR   ] --- 0 != 1
[  FAILED  ] test_a6_bad_config
[  PASSED  ] 8 test(s).
```

After the validation lands:

```
$ cmake --build build --target test_iems_ev_alloc_avg -j$(nproc)   # rc=0, 0 warnings
$ ./build/tests/test_iems_ev_alloc_avg                              # rc=0
A6 time_a negative
A6 time_b negative
A7 property cases=10000 failing_cases=0 failures=0
[  PASSED  ] 9 test(s).
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_alloc_avg' --output-on-failure                # rc=0
1/1 Test #158: test_iems_ev_alloc_avg ...........   Passed    0.02 sec
100% tests passed, 0 tests failed out of 1
```

Raw logs: `/tmp/p5-03c-ev-alloc-avg-verify/green-build.log`,
`green-ctest.log`, `green-direct.log`, `final-build.log`,
`final-ctest.log`, `final-test-output.log`, `red-amendment.log`,
`green-amendment.log`, `tip-ctest.log`.

Case counts: 9 cmocka test functions (A1, A1b, A2, A3, A4, A5, A6 bad-config,
A6 legal edges, A7) and 10,000 generated property groups. Each A6 double field
is covered with both a NaN and a negative value, and after the rule-7
correction both negative charge times are covered too (16 table cases) plus
NULL io/piles/weight/assigned, count 31, count 30 legal, count 0 legal, and
NULL optional outputs. The property test asserts the independent oracle for
every pile's weight and assignment plus remaining, no_weight, determinism, the
non-negative bounds, and the sum + remaining invariant; 0 counterexamples,
0 failing cases.

## Mutations (A8)

Applied to the green implementation, the focused target rebuilt and the binary
run directly, then `git checkout -- cmd/iems/iems_ev_alloc_avg.c` and the green
run repeated. Direct-binary rc is the number of failed test functions (cmocka);
every restore was rc=0 with `[ PASSED ] 9 test(s)`.

| id | mutation | observed red | mutant rc | restored | log |
| --- | --- | --- | --- | --- | --- |
| a | demand coefficient 2.0 -> 1.0 | A1 w0 3.658333 vs 4.158333; also A1b, A2, A4, A5, A7 | 5 | 0 | `mutation-a.log` |
| b | all_time denominator counts only online piles | A5 w0 4.158333 vs 3.890476; A7 | 2 | 0 | `mutation-b.log` |
| c | power_remain decrements by each assignment | A1 remaining 20 vs 60; **A1b pile0 is cut to 7.860835 vs 10**; A2, A4, A5, A7 | 6 | 0 | `mutation-c.log` |
| d | idle (real_power 0) pile keeps a weight | A2 idle weight 5.8 vs 0; A3 w0 5.8 vs 0; A7 | 3 | 0 | `mutation-d.log` |
| e | util no longer clamped to 1 | **A1b w1 11.747222 vs 9.247222; A7. A1 stays green since its 0.5/0.75 ratios do not trigger the clamp** | 2 | 0 | `mutation-e.log` |
| f | drop negative `charge_time_a_s`/`charge_time_b_s` validation (rule-7 correction) | A6 red on `time_a negative` (then `time_b negative`); 8/9 functions pass | 1 | 0 | `mutation-f.log` |

All logs live under `/tmp/p5-03c-ev-alloc-avg-verify/` and include the applied
diff, the mutant test output, and the restored green run.

## Guards (A9)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .   # rc=0
$ python3 ci/scripts/check_stack_usage.py --root .         # rc=0
$ python3 ci/scripts/check_alloc_null.py --root .          # rc=0
$ python3 ci/scripts/check_component_boundary.py --root .  # rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .     # rc=0
```

Last lines:

```
[ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
[STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
[ALLOC_NULL_GUARD] No violations.
[COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
[PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
```

Raw log: `/tmp/p5-03c-ev-alloc-avg-verify/guards.log`.

## Deviations and residuals

1. **Ticket A8(e) mispredicts its catcher.** A8(e) says "util 不 clamp 1 -> A1
   红", but A1's util ratios are 10/20 = 0.5 and 30/40 = 0.75, both below 1, so
   removing the clamp cannot change A1. The mutation reddens A1b (80/40 = 2)
   and A7; A1 stays green because its 0.5/0.75 ratios do not trigger the clamp.
   The implementation and the asserted outputs are unchanged.
2. **A1b rounding.** The ticket states assigned1 = 71.96 and remaining = 18.04
   (2 decimals); the exact spec values are 71.962818849... and
   18.037181150.... The test asserts the exact fractions. Not a conflict.
3. **Negative charge durations (resolved).** Rule 7 was corrected on 2026-11-28
   to make a negative `charge_time_a_s`/`charge_time_b_s` BAD_CONFIG, because
   it can drive all_time negative and weight below the non-negative invariant.
   The red commit `62f4ae6d` adds the contract line and the two A6 cases (A6
   red, 8/9), the green commit `5b380165` adds the check (9/9), and mutation f
   drops it again to prove A6 catches the regression. All accepted inputs now
   satisfy weight >= 0.
4. **Diff size.** 1,067 inserted lines across the five code/CMake files at the
   final tree (header 99, implementation 135, test 829, four CMake lines); the
   first green commit was 1,031 before the rule-7 cases. This exceeds the
   ticket's "diff 预期 <400 行"; the bulk is the required A1-A7 cases,
   per-field BAD_CONFIG table, factor printing and the independent 10k oracle.
   No production module is modified.
5. **A8(c) arithmetic in the ticket.** The ticket's "若 power_remain 递减则
   64.76" assumes an ascending traversal. v3 sorts by descending weight, so the
   decrement mutant lets pile1 take its fixed share first and cuts pile0
   (assigned0) to 7.860835. A1b reddens either way because it asserts both the
   fixed 71.962819 and assigned0 = 10.
6. **`count > 30` output zeroing.** BAD_CONFIG zeroes `min(count, 30)` entries
   of each non-NULL per-pile output so a caller that sized by the module cap is
   not written past; the test pins that index 30 stays untouched. Same
   convention as `iems_ev_alloc_fcfs`.
7. **Process.** The installed pstack 0.15.36 plugin ships skills but no
   `playbooks/` directory, so the Feature playbook could not be read; the
   ticket's red-first, mutation, guard and verify.md process was followed
   directly.
8. Not run, per the ticket and parent brief: full ctest, architecture gates,
   ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push, no
   merge, `/home/edge/test-platform` untouched.

## Files

- `/tmp/iems-p5-03c-ev-alloc-avg/wt/cmd/iems/iems_ev_alloc_avg.h` (new contract)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/cmd/iems/iems_ev_alloc_avg.c` (new implementation)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/tests/test_iems_ev_alloc_avg.c` (new tests)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/tests/CMakeLists.txt` (add test target)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/verify.md` (this file)
