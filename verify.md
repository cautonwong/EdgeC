# P5-03c slice EV-alloc-fcfs verify: pure v3 FCFS pile allocation (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-alloc-fcfs/wt`, branch
`worktree-P5-03c-ev-alloc-fcfs`, base `integration-night-2026-11-27`
`8d48e170`. Not pushed, not merged. New files only: the module header and
source, the test, and one registration line in each of the two CMakeLists.

- Red commit `9d8bb5b4` (`9d8bb5b4`): contract header, stub returning OK
  without writing, A1-A9 tests including the 10k property case, both CMake
  registrations.
- Green commit `69304ef8` (`69304ef8`): the allocation implementation.
- Style commit `133c47d8` (`133c47d8`): clang-format only; focused ctest
  re-run green (`style-build.log`, `style-ctest.log`). This verify file is
  committed after it.

## Goal

Migrate only the FCFS arm of live v3
`src/ems/evhub_management.c:43-95` to a pure
`iems_ev_alloc_fcfs(input)`: `remain = max(limit - offline_total, 0)`, order
piles by descending `max(charge_time_a_s, charge_time_b_s)`, allocate
`min(max(need, min), rated, remain)` under the v3 three-branch rule, and
return the per-pile assignment plus the unspent remainder. Base/avg
strategies, strategy selection, PilesHandler, BESS coupling, IO and threads
stay out.

## Live v3 source and mapping

`/home/edge/iems_v3/src/ems/evhub_management.c`:

- `:43-55` `compare_pcu_by_charge_time`: descending
  `MAX(charge_time_A, charge_time_B)`.
- `:60-61` `power_remain = MAX(power_limit - total_offline_power, 0)`.
- `:67` `qsort` over the pile array (unstable on ties).
- `:68` loop while `i < num_of_PCU && power_remain > 0`.
- `:70` participation gate `valid && need_power > 0 && offline == false`.
- `:72-84` `power = need_power`; `>` rated -> rated; else `<` min -> min.
- `:85-86` `assigned = MIN(power, power_remain)`; `power_remain -= assigned`.

EdgeC writes `assigned_kw` by the original index and zeroes non-participants,
so the caller does not restore the sorted order. Ties are broken by ascending
original index; v3's `qsort` leaves them undefined, and ticket rule 3 makes
the tie-break an explicit reproducibility deviation.

## Data shape

`iems_ev_pile_t` carries `valid`, `offline`, `need_kw`, `rated_kw`, `min_kw`,
`charge_time_a_s`, `charge_time_b_s`. `iems_ev_alloc_input_t` carries the pile
array and count, `limit_kw`, `offline_total_kw`, the caller-owned
`assigned_kw[count]` and the optional `remaining_kw`. `IEMS_EV_ALLOC_MAX_PILES`
is 30, from `docs/design/strategy-classification.tsv` `ev_allocation`: 120
points/cycle at 2 reads + 2 writes per pile, at most 30 piles. The sort uses a
30-entry index array on the stack.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-alloc-fcfs/wt`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_alloc_fcfs -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_alloc_fcfs' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_alloc_fcfs

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

### Red first (`9d8bb5b4`, stub returns OK and writes nothing)

Configure rc=0, build rc=0. Focused ctest rc=8, all nine tests fail:

```
1/1 Test #155: test_iems_ev_alloc_fcfs ..........***Failed    0.17 sec
[==========] tests: 9 test(s) run.
...
A9 property cases=10000 failing_cases=10000 failures=414512
[  PASSED  ] 0 test(s).
 9 FAILED TEST(S)

0% tests passed, 1 tests failed out of 1
```

Raw: `/tmp/p5-03c-ev-alloc-fcfs-verify/red-build.log`,
`red-ctest.log` (the property stub fails every generated case, so the log is
414,599 lines).

### Green (`69304ef8`)

Build rc=0, direct run rc=0, focused ctest rc=0:

```
1/1 Test #155: test_iems_ev_alloc_fcfs ..........   Passed    0.03 sec

100% tests passed, 0 tests failed out of 1
```

Direct run: `[ PASSED ] 9 test(s).` and
`A9 property cases=10000 failing_cases=0 failures=0`. Per-pile intermediates
print in every vector, for example:

```
A1 limit=100.000 offline=0.000 count=2
  pile[0] valid=1 offline=0 need=60.000 rated=50.000 min=5.000 timeA=10 timeB=0
  pile[1] valid=1 offline=0 need=80.000 rated=80.000 min=10.000 timeA=20 timeB=0
  status=0
  -> remain=0.000 assigned=[20.000, 80.000]
A6/A7 limit=10.000 offline=0.000 count=2
  pile[0] valid=1 offline=0 need=8.000 rated=8.000 min=0.000 timeA=5 timeB=9
  pile[1] valid=1 offline=0 need=8.000 rated=8.000 min=0.000 timeA=9 timeB=0
  status=0
  -> remain=0.000 assigned=[8.000, 2.000]
```

Raw: `/tmp/p5-03c-ev-alloc-fcfs-verify/green-build.log`,
`green-ctest.log`, `green-direct.log`.

## Hand-derived expectations (before implementation, not from a run)

| Vector | Derivation | Expected | Observed |
| --- | --- | --- | --- |
| A1 | `remain0 = max(100-0,0) = 100`; keys max(10,0)=10, max(20,0)=20 -> order [1,0]; pile 1: 80 not > 80, not < 10 -> power 80, assigned min(80,100)=80, remain 20; pile 0: 60 > 50 -> power 50, assigned min(50,20)=20, remain 0 | `[20, 80]`, remain 0 | `assigned=[20.000, 80.000]`, remain 0 |
| A2 | 2 not > 100, 2 < 6 -> power 6; min(6,100)=6 | `[6]`, remain 94 | `[6.000]`, remain 94 |
| A3 | 90 > 40 -> power 40; min(40,100)=40 | `[40]`, remain 60 | `[40.000]`, remain 60 |
| A4 | `remain0 = 100-30 = 70`; pile 1 power 80, assigned min(80,70)=70, remain 0; pile 0 gets 0 | `[0, 70]`, remain 0 | `[0.000, 70.000]`, remain 0 |
| A5 | invalid, offline, need 0 all skip; only the valid need-10 pile takes min(10,100)=10 | `[0,0,0,10]`, remain 90 | matches |
| A6 | `remain0 = 10`; keys max(5,9)=9 and max(9,0)=9 tie -> index order [0,1]; pile 0 power 8, assigned min(8,10)=8, remain 2; pile 1 assigned min(8,2)=2, remain 0 | `[8, 2]`, remain 0 | `[8.000, 2.000]`, remain 0 |
| A7 | same tie; reversing the index tie-break alone gives `[2, 8]` | index 0 first | A6/A7 asserts it |
| A8 | NULL in/piles/assigned, count 31, NaN limit/need, `+inf` rated, negative limit/offline/rated -> BAD_CONFIG, assigned all 0, remaining 0; count 0 and `remaining_kw == NULL` are legal | status BAD_CONFIG / OK | matches |
| A9 | 10k generated groups; oracle is a second spec-derived implementation (selection sort, explicit tie-break) compared exactly | 0 counterexamples | `failing_cases=0 failures=0` |

A1 note: removing the rated-cap branch does not change A1, because the
20 kW residue is below both need 60 and rated 50, so both give 20. A3 is the
vector that isolates the cap; mutation b confirms this.

A6 note: the two piles reach the same key through different fields (pile 0
via B=9, pile 1 via A=9), so A6/A7 also pin `max(charge_time_a_s,
charge_time_b_s)` rather than either field alone.

## Property test (A9)

10,000 deterministic cases, fixed xorshift64 seed. Counts include 0, 1 and 30
piles (every 991st, 997th and 1000th case) and random 0..30 otherwise. Power
values mix boundary constants (0, 1e-9, 1, 2, 5, 6, 7, 10, 30, 50, 60, 80,
100, 1000, negatives) with random reals; charge times include negatives and
frequent ties; `offline_total` sometimes exceeds `limit`. Per case the test
asserts OK, bit-identical output on a second call (determinism), finite
non-negative assignments, skipped piles exactly 0, participating
`assigned <= max(power, remain_before)`, `sum(assigned) + remain ==
max(limit-offline, 0)` within tolerance, and exact agreement with the oracle.
0 counterexamples.

## Guards (A11)

| Guard | rc | Final line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `/tmp/p5-03c-ev-alloc-fcfs-verify/guard-*.log`.

## Mutations (A10)

Each mutation was applied to the committed implementation, built, run red,
then restored with `git checkout -- cmd/iems/iems_ev_alloc_fcfs.c`, rebuilt
and run green. Every red run was ctest rc=8; every restore run was 9/9 green,
ctest rc=0.

| # | Mutation | Expected red | Observed red tests | Patch/log prefix |
| --- | --- | --- | --- | --- |
| a | time compare `>` -> `<` (ascending order) | A1 | A1, A4, A8_legal_edges, A9 | `mutation-a-sort-ascending` |
| b | delete the `need > rated` branch | A1/A3 per ticket; A1 is shielded by the 20 kW residue | A3, A9 | `mutation-b-no-rated-cap` |
| c | delete the `need < min` floor | A2 | A2, A9 | `mutation-c-no-min-floor` |
| d | drop the offline deduction | A4 | A4, A8_legal_edges, A9 | `mutation-d-no-offline-deduction` |
| e | reverse the index tie-break (`<` -> `>`) | A6 | A6/A7, A9 | `mutation-e-reverse-tie-break` |

Raw under `/tmp/p5-03c-ev-alloc-fcfs-verify/`: one `.patch` (the exact diff),
`-build.log`, `-ctest.log`, `-restore-build.log`,
`-restored-green.log` per mutation. Example red line (mutation b):

```
MISMATCH A3 pile0 actual=90.000000000000 expected=40.000000000000
[  FAILED  ] test_a3_rated_cap
```

## Deviations, choices and residuals

- Tie-break: ascending original index on equal charge time, per ticket rule
  3. v3's `qsort` is unstable, so this is the documented reproducibility
  deviation rather than a v3 divergence.
- Ticket rule 5 says `count==0` is legal with `remaining=0`. With no piles
  `sum(assigned) == 0`, so invariant 1 forces `remaining =
  max(limit-offline, 0)`, which is 0 only when `limit == offline`. The test
  pins both readings: limit 50/offline 50 -> remaining 0, and limit
  50/offline 0 -> remaining 50 (invariant 1). The implementation follows the
  invariant; the property test includes count-0 cases with arbitrary limits.
- Negative `rated_kw` or `min_kw` returns BAD_CONFIG. Ticket rule 5
  explicitly lists both, and rule 4 with a negative rated would emit a
  negative assignment, breaking the non-negative-assigned invariant. The A8
  suite pins negative and NaN min plus NaN offline_total.
- BAD_CONFIG zeroes at most `IEMS_EV_ALLOC_MAX_PILES` entries of
  `assigned_kw`. The interrogation found that zeroing `count` entries with
  `count == 31` wrote past a 30-slot caller buffer; the loop is now capped and
  a 31-slot test pins index 30 untouched.
- Diff size: production is 169 added lines (header 77, source 91, CMake 1),
  under the ticket's 300-line expectation. Tests add 573 lines (570 + 3
  CMake); the nine vector groups, per-pile printing and the oracle account
  for it, and no gate enforces the number.
- The property oracle is a second spec-derived implementation, not a copy of
  the module: selection sort and a separately written three-branch allocator.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN/
  TSAN, v3 trace parity (P0-04a), coordinator/app wiring, base/avg policies.
- AGENTS.md 独立预期: the A1/A6 derivations above were written before the
  green implementation. A verifier should still independently derive one
  value, e.g. A1 [20,80]/0 or A6 [8,2]/0, from the ticket and
  `evhub_management.c:43-95`.
- This file replaces the tracked EV-active `verify.md` inherited from
  `8d48e170`; that slice's evidence remains in git history.

## Post-interrogation fix 2026-11-28: rule-5 vectors and the zero cap

Interrogation confirmed the allocator math matches v3 everywhere it could run
(100k sort cases, branches, offline, determinism), but found two test gaps and
one out-of-bounds write:

1. Rule-5 clauses were unpinned: dropping the negative-min check or the
   non-finite offline_total check left the suite green. A8 now feeds negative
   min, NaN min and NaN offline_total.
2. BAD_CONFIG zeroed `count` entries; with `count=31` that wrote
   `assigned[30]`, past a 30-slot buffer (ASAN confirmed). The loop is capped
   at `IEMS_EV_ALLOC_MAX_PILES`; the 31-slot test now asserts index 30 is
   untouched.

Red first: `MISMATCH A8 count31 no write past cap actual=0 expected=1`.
Mutations (red, restored 9/9):

```
m1a_drop_min_ge        FAILED test_a8_bad_config
m2_drop_offline_finite FAILED test_a8_bad_config
m3_write_count         FAILED test_a8_bad_config
```

m1b (drop only `isfinite(min)`) stays green because `min >= 0` already
rejects NaN; that clause is redundant, not a gap. Five guards on the fixed
tree: all rc=0. Logs under `/tmp/p5-03c-ev-alloc-fcfs-verify/fix-*.log` and
`mutation-fix-*.log`.
