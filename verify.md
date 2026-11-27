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
- Evidence v1: `8bccb0177311e40e8fe4c191112605c2cd81faee` (first verify.md plus
  a whitespace-only `clang-format` pass).
- Rule-7 correction red: `62f4ae6de28f0f38b72243d0d955f10e6b6b42fe` (contract
  line plus two A6 negative-duration cases; A6 red, 8/9 functions pass).
- Rule-7 correction green: `5b380165ab3c69d9b5ff3a420f81c7215c4659a9`
  (negative `charge_time_a_s`/`charge_time_b_s` is BAD_CONFIG; 9/9 pass).
- Interrogation fixes: `bcbe4bb2dcce2d6188d0b29c2255641b93d2e977` (divide-first
  demand term and share, dead sort removed, `total_need` computed internally,
  finite-output guard, A1c/A1d; 11/11 pass).
- Evidence v3: this file's update (the commit that carries it).

## Revised contract reflected here

- `total_need = sum(need over valid && !offline)` is computed inside the
  function; `total_need_kw` no longer exists in the io struct, so the caller
  cannot supply a mismatched need total (the P1 class is gone).
- Demand term is `2.0 * (need / avg_demand)` and the first-pass share is
  `power_remain * (weight / total_weight)`: dividing first keeps legal
  1e308-scale inputs finite (A1c).
- Piles are visited in input order. The old descending-weight traversal and
  its tie-break were unobservable (every output is index-keyed and
  power_remain does not decrement), so the sort and tie-break are removed.
- If any weight, `total_weight`, assigned or remaining is non-finite after the
  computation, the result is BAD_CONFIG with the normal zeroing.
- `total_need / charging_count` can underflow to 0 for subnormal needs; the
  `avg_demand > 0` guard then skips the demand term. This is a double
  representation limit, documented in the header and pinned by A1d; no exact
  real arithmetic is attempted.

## Expected values derived from the spec, not the implementation

Rule 2 (weight), for a valid && !offline pile with real_power > 0:

```
total_need = sum(need over valid && !offline)
avg_demand = total_need / charging_count
avg_rated  = sum(rated over valid && !offline) / charging_count
all_time   = sum(time_a + time_b over valid piles, offline included)
start      = all_time > 0 ? self_time / all_time : 1
util       = rated > 0 ? min(1, need / rated) : 0
weight     = 1 + (avg_demand > 0 ? 2.0 * (need / avg_demand) : 0)
               + (avg_rated  > 0 ? 0.8 * rated / avg_rated : 0)
               + 1.5*start + 2.5*util
```

Rule 4: `power_remain = max(limit - offline_total, 0)`, assigned is
`min(power_remain * (weight / total_weight), need)`, `power_remain` does not
decrement, and piles are visited in input order. Rule 6:
`remaining = max(limit - offline_total - sum(assigned), 0)`.

### A1

piles: (need 10, rated 20, real 5, time 10) and (need 30, rated 40, real 5,
time 30); limit 100, offline 0.

```
charging_count = 2, total_need = 40, avg_demand = 20, avg_rated = 30
all_time = 10 + 30 = 40
w0 = 1 + 2*(10/20) + 0.8*20/30 + 1.5*(10/40) + 2.5*min(1,10/20)
   = 1 + 1 + 8/15 + 3/8 + 5/4 = 499/120 = 4.158333333...
w1 = 1 + 2*(30/20) + 0.8*40/30 + 1.5*(30/40) + 2.5*min(1,30/40)
   = 1 + 3 + 16/15 + 9/8 + 15/8 = 121/15 = 8.066666666...
total_weight = 499/120 + 968/120 = 1467/120 = 12.225
assigned0 = min(100*(499/120)/(1467/120), 10) = min(34.01499..., 10) = 10
assigned1 = min(100*(968/120)/(1467/120), 30) = min(65.98500..., 30) = 30
remaining = 100 - 0 - 40 = 60
```

### A1b (power_remain does not decrement; input-order decrement is 64.76)

same piles with pile1 need 80.

```
avg_demand = 90/2 = 45, avg_rated = 30, all_time = 40
w0 = 1 + 2*(10/45) + 16/30 + 3/8 + 5/4 = 1297/360 = 3.602777777...
w1 = 1 + 2*(80/45) + 32/30 + 9/8 + 5/2 = 3329/360 = 9.247222222...
total_weight = 4626/360 = 12.85
assigned0 = min(100*(1297/360)/(4626/360), 10) = min(28.0372..., 10) = 10
assigned1 = min(100*(3329/360)/(4626/360), 80) = 166450/2313
          = 71.962818849...
remaining = 100 - 10 - 71.962818849... = 41720/2313 = 18.037181150...
```

The ticket rounds assigned1 to 71.96; the test asserts the exact fraction. A
decrementing power_remain in input order assigns pile0 10 first, then
`90 * 9.247222... / 12.85 = 64.766536...` to pile1, exactly the ticket's 64.76
(A8(c) mutation). The fixed-remain answer 71.962819 is what A1b asserts.

### A1c (extreme legal doubles)

single pile need=rated=1e308, real 1, time 1, limit 100:

```
avg_demand = 1e308, avg_rated = 1e308, all_time = 1, start = 1, util = 1
weight = 1 + 2*(1e308/1e308) + 0.8*1e308/1e308 + 1.5 + 2.5
       = 1 + 2 + 0.8 + 1.5 + 2.5 = 7.8
assigned = min(100 * (7.8/7.8), 1e308) = 100, remaining = 0
```

two piles need=rated=8e307, real 1, time 1 each, limit 1e308:

```
total_need = 1.6e308, avg_demand = avg_rated = 8e307, all_time = 2
start = 0.5, util = 1
weight = 1 + 2*(8e307/8e307) + 0.8*8e307/8e307 + 0.75 + 2.5
       = 1 + 2 + 0.8 + 0.75 + 2.5 = 7.05 each; total_weight = 14.1
share = 1e308 * (7.05/14.1) = 1e308 * 0.5 = 5e307 each
assigned = 5e307 each (below need 8e307), sum = 1e308, remaining = 0
```

Multiply-first goes wrong: `2.0 * 1e308` is inf, so the single-pile weight is
inf and the share becomes `100 * (inf/inf)` = NaN; the finite guard then returns
BAD_CONFIG instead of 7.8/100. In the pair case the multiply-first share
`1e308 * 7.05` overflows to inf and `min(inf, 8e307)` caps at 8e307, not 5e307.
Mutation g reproduces the old order and A1c goes red.

### A1d (subnormal underflow representation limit)

three piles: p0 need = min_subnormal, rated 0, real 1; p1/p2 need 0, rated 0,
real 1; all times 0; limit 100.

```
total_need = min_subnormal = 4.9406564584124654e-324
total_need / 3 underflows to 0, so avg_demand == 0 and the demand term is
skipped by the avg_demand > 0 guard
avg_rated = 0, all_time = 0 -> start = 1, util = 0
weight = 1 + 0 + 0 + 1.5 + 0 = 2.5 for each pile; total_weight = 7.5
assigned0 = min(100*(2.5/7.5), min_subnormal) = min_subnormal
assigned1 = assigned2 = 0 (need 0)
remaining = 100 - min_subnormal = 100 (rounds back)
```

### A5 (all_time includes valid offline piles)

A1 piles plus a valid offline pile (time 100, real 0). `charging_count` stays
2 and the offline pile's weight is 0, but `all_time = 140`.

```
w0 = 1 + 1 + 8/15 + 1.5*(10/140) + 1.25 = 817/210 = 3.890476190...
w1 = 1 + 3 + 16/15 + 1.5*(30/140) + 1.875 = 6101/840 = 7.263095238...
```

Excluding the offline pile from the denominator would give all_time 40 and
w0 = 4.158333, which A5 catches.

Independent check: the property oracle recomputes every factor from the same
rule text with a selection-sort traversal and a different expression grouping;
it shares no helper with the implementation. Order is deliberately different
and unobservable.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON                        # rc=0
```

Red run (rejecting stub, first round):

```
$ cmake --build build --target test_iems_ev_alloc_avg -j$(nproc)   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_alloc_avg' --output-on-failure                # rc=8
[==========] tests: 9 test(s) run.
[  PASSED  ] 0 test(s).
0% tests passed, 1 tests failed out of 1
```

Green run at `bcbe4bb2` (11/11 functions; the focused ctest command is rc=0):

```
$ cmake --build build --target test_iems_ev_alloc_avg -j$(nproc)   # rc=0, 0 warnings
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_alloc_avg' --output-on-failure                # rc=0
1/1 Test #158: test_iems_ev_alloc_avg ...........   Passed    0.02 sec
100% tests passed, 0 tests failed out of 1
```

Direct binary at the revised contract (key lines; every weight factor is
printed for A1/A1b/A2/A4/A5 and the new cases):

```
A1  weight[0]=4.15833 assigned[0]=10    weight[1]=8.06667 assigned[1]=30    remaining=60
A1b weight[0]=3.60278 assigned[0]=10    weight[1]=9.24722 assigned[1]=71.9628 remaining=18.0372
A1c single: status=0 weight[0]=7.8 assigned[0]=100 remaining=0
A1c pair:   status=0 weight[0]=7.05 weight[1]=7.05 assigned=5e+307 each remaining=0
A1d:        status=0 weight=2.5 each assigned[0]=4.94066e-324 remaining=100
A2 weight[0]=0 assigned[0]=0 (real_power 0)
A3 status=0 no_weight=1 remaining=75 (limit 100, offline 25)
A4 weight[0]=4.5 assigned[0]=10 (rated 0 -> util 0, all_time 0 -> start 1)
A5 weight[0]=3.89048 weight[1]=7.2631 weight[2]=0 remaining=60
A7 property cases=10000 failing_cases=0 failures=0
[  PASSED  ] 11 test(s).
```

Red evidence for the overflow fix: mutation g restores the pre-fix
multiply-first order on the fixed code and A1c goes red (`A1c` single returns
status=1 BAD_CONFIG instead of weight 7.8/assigned 100; rc=1).

Raw logs: `/tmp/p5-03c-ev-alloc-avg-verify/red-ctest.log`,
`green-ctest.log`, `green-direct.log`, `red-amendment.log`,
`green-amendment.log`, `amendment2-build.log`, `amendment2-test.log`,
`amendment2-ctest.log`, `tip-ctest.log`.

Case counts: 11 cmocka test functions (A1, A1b, A1c, A1d, A2, A3, A4, A5,
A6 bad-config, A6 legal edges, A7) and 10,000 generated property groups. A6
covers each remaining input double field with a NaN and a negative value
(12 cases), both negative charge times, NULL io/piles/weight/assigned, count
31, count 30 legal, count 0 legal, and NULL optional outputs. The property test
asserts the independent oracle for every pile's weight and assignment plus
remaining, no_weight, determinism, the non-negative bounds, and the
sum + remaining invariant; 0 counterexamples, 0 failing cases.

## Mutations (A8, re-run under the revised contract)

Applied to `bcbe4bb2`, the focused target rebuilt and the binary run directly,
then `git checkout -- cmd/iems/iems_ev_alloc_avg.c` and the green run repeated.
Direct-binary rc is the number of failed test functions (cmocka); every restore
was rc=0 with `[ PASSED ] 11 test(s)`.

| id | mutation | observed red | mutant rc | restored | log |
| --- | --- | --- | --- | --- | --- |
| a | demand coefficient 2.0 -> 1.0 | A1 w0 3.658333 vs 4.158333; A1b, A2, A4, A5, A1c, A7 | 7 | 0 | `mutation-a.log` |
| b | all_time denominator counts only online piles | A5 w0 4.158333 vs 3.890476; A7 | 2 | 0 | `mutation-b.log` |
| c | power_remain decrements in input order | A1b assigned1 **64.766536 vs 71.962819** (pile0 keeps 10); A1 remaining 20 vs 60; A1c pair assigned1 2.5e307 vs 5e307; A2, A4, A5, A7 | 7 | 0 | `mutation-c.log` |
| d | idle (real_power 0) pile keeps a weight | A2 idle weight 5.8 vs 0; A3 w0 5.8 vs 0; A7 | 3 | 0 | `mutation-d.log` |
| e | util no longer clamped to 1 | A1b w1 11.747222 vs 9.247222; A7. A1 stays green: its 0.5/0.75 ratios do not trigger the clamp | 2 | 0 | `mutation-e.log` |
| f | drop negative charge-time validation | A6 red on `time_a negative` (then `time_b negative`) | 1 | 0 | `mutation-f.log` |
| g | multiply-first demand term and share (the pre-fix order) | A1c single returns BAD_CONFIG (status=1) instead of weight 7.8/assigned 100; rc=1 | 1 | 0 | `mutation-g.log` |
| h | drop the finite-output guard | **survives, rc=0**; see deviation 5 | 0 | 0 | `mutation-h.log` |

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
   and A7; A1 stays green because its ratios do not trigger the clamp.
2. **A1b rounding.** The ticket states assigned1 = 71.96 (2 decimals); the
   exact spec value is 71.962818849.... The test asserts the exact fraction.
3. **Negative charge durations (resolved).** Rule 7 was corrected on 2026-11-28
   to make a negative `charge_time_a_s`/`charge_time_b_s` BAD_CONFIG. Red
   `62f4ae6d`, green `5b380165`, mutation f proves A6 catches a regression.
4. **Dead sort removed.** The descending-weight traversal and tie-break had no
   observable effect; an interrogation mutant that removed them survived, so
   they are gone. Piles are visited in input order and every output is
   index-keyed. A8(c)'s 64.76 is now the input-order decrement result
   (assigned1 = 64.766536, assigned0 stays 10), not the old 7.86.
5. **Finite guard is defense in depth (mutation h survives).** With divide-first
   and validated inputs, weight is bounded by `1 + 2*30 + 0.8*30 + 1.5 + 2.5`
   = 89, total_weight by 30*89 = 2,670, and the share ratio by 1, so no legal
   input reaches a non-finite output: mutation h has no observable effect today.
   The guard costs one `isfinite` loop and fails closed if an overflow-producing
   operation is reintroduced; mutation g shows it firing on the old
   multiply-first order. A1c pins the guard's contract.
6. **F3 subnormal representation limit.** `total_need / charging_count` can
   underflow to 0; the `avg_demand > 0` guard skips the term. A1d pins the
   behavior and the header documents it as a double limit, not a defect. No
   exact real arithmetic is attempted.
7. **Diff size.** 1,129 inserted lines across the five code/CMake files at the
   final tree (header 116, implementation 130, test 879, four CMake lines).
   This exceeds the ticket's "diff 预期 <400 行"; the bulk is the required
   A1-A7 cases, A1c/A1d extremes, per-field BAD_CONFIG table, factor printing
   and the independent 10k oracle. No production module is modified.
8. **`count > 30` output zeroing.** BAD_CONFIG zeroes `min(count, 30)` entries
   of each non-NULL per-pile output so a caller that sized by the module cap is
   not written past; the test pins that index 30 stays untouched.
9. **Process.** The installed pstack 0.15.36 plugin ships skills but no
   `playbooks/` directory, so the Feature playbook could not be read; the
   ticket's red-first, mutation, guard and verify.md process was followed
   directly.
10. Not run, per the ticket and parent brief: full ctest, architecture gates,
    ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push, no
    merge, `/home/edge/test-platform` untouched.

## Files

- `/tmp/iems-p5-03c-ev-alloc-avg/wt/cmd/iems/iems_ev_alloc_avg.h` (new contract)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/cmd/iems/iems_ev_alloc_avg.c` (new implementation)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/tests/test_iems_ev_alloc_avg.c` (new tests)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/tests/CMakeLists.txt` (add test target)
- `/tmp/iems-p5-03c-ev-alloc-avg/wt/verify.md` (this file)
