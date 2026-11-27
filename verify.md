# P5-03c slice EV-alloc-base verify: pure v3 base refinement (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-alloc-base/wt`, branch
`worktree-P5-03c-ev-alloc-base`, base `integration-night-2026-11-27`
`cd114148`. Not pushed, not merged. New files only: the module header and
source, the test, and one registration line block in each of the two
CMakeLists.

- Red commit `113ee2ad`: contract header, stub returning OK without writing,
  A1-A9 tests including the 10k property case, both CMake registrations.
- Green commit `205233e1`: the four-stage implementation.
- Style commit `b7e978f7`: clang-format only; focused run green again
  (`style-build.log`, `style-direct.log`).
- This verify file is committed after the style commit. It replaces the
  tracked PF-cycle `verify.md` inherited from `cd114148`; that slice's
  evidence remains in git history.

## Goal

Migrate the three base arms of live v3
`src/ems/evhub_management.c` into one pure
`iems_ev_alloc_base(io)` that refines the assigned kW an earlier arm (FCFS or
weighted average) already wrote. It runs the v3 order, minimum fill, need
fill, over-limit trim then pause, and idle fill, and writes only
`assigned_kw`. Strategy selection, the FCFS and average arms, IO, device
writes, threads and the coordinator stay out.

## Live v3 source and mapping

`/home/edge/iems_v3/src/ems/evhub_management.c`:

- `:95-156` `base_useAvailablePower`: available power, old below-min assigned
  added to the budget, minimum fill, need fill.
- `:158-217` `base_powerValidate`: total over `limit + 0.01`, trim to min from
  the array tail, then pause from the tail.
- `:219-260` `base_idleChargerPowerAssign`: total2 over every valid pile
  (offline included), idle pool, idle fill with no decrement.
- `:13` of `evhub_management.h`: `MIN_CHARGER_SET_POWER 0.0f`, the value the
  pause and idle-else branches write.
- `:827-833`: the call order `assignPower`, `useAvailablePower`,
  `powerValidate`, `idleChargerPowerAssign`.

EdgeC deviation ordered by the ticket: v3's idle loop is
`for (i=0; i<=num; i++)`, an out-of-bounds read on the last iteration. The
EdgeC loop is `i < count`; the last pile is still visited. A7 pins the last
pile and count 31.

## Data shape

`iems_ev_base_pile_t` carries `valid`, `offline`, `need_kw`, `rated_kw`,
`min_kw`, `assigned_kw` (in from the earlier arm, out refined),
`real_power_kw`, and both charge times. `iems_ev_alloc_base_io_t` carries the
mutable pile array and count, `limit_kw`, `offline_total_kw`, and the optional
`remaining_kw` and `idle_count` outputs. `IEMS_EV_BASE_MAX_PILES` is 30, from
`docs/design/strategy-classification.tsv` `ev_allocation`: 120 points/cycle
at 2 reads + 2 writes per pile, at most 30 piles. The sort uses a 30-entry
stack index array.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-alloc-base/wt`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_alloc_base -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_alloc_base' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_alloc_base

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

### Red first (`113ee2ad`, stub returns OK and writes nothing)

Configure rc=0, build rc=0. Focused run rc=15, all 15 tests fail; ctest rc=8:

```
[==========] tests: Running 15 test(s).
A9 property cases=10000 failing_cases=10000 failures=100313
[==========] tests: 15 test(s) run.
[  PASSED  ] 0 test(s).
 15 FAILED TEST(S)
```

Raw: `/tmp/p5-03c-ev-alloc-base-verify/red-build.log`,
`red-direct.log`, `red-ctest.log`.

### Green (`205233e1`, rerun at `b7e978f7`)

Build rc=0, direct run rc=0, focused ctest rc=0:

```
[==========] tests: 15 test(s) run.
[  PASSED  ] 15 test(s).
A9 property cases=10000 failing_cases=0 failures=0

1/1 Test #158: test_iems_ev_alloc_base ..........   Passed    0.04 sec
100% tests passed, 0 tests failed out of 1
```

Raw: `green-build.log`, `green-direct.log`, `green-ctest.log`,
`final-ctest.log`. Every vector prints each pile in and out plus the
independent model's stage counters, for example:

```
A1 limit=100.000 offline=0.000 count=2
  in pile[0] ... need=50.000 rated=60.000 min=10.000 assigned=2.000 real=1.000 timeA=10 timeB=0
  in pile[1] ... need=40.000 rated=40.000 min=5.000 assigned=3.000 real=1.000 timeA=20 timeB=0
  stages available=95.000 budget=100.000 idle_pool=10.000 min_filled=2 min_zeroed=0 need_filled=2 trim_min=0 paused=0 idle_hits=0
  out pile[0] ... assigned=50.000
  out pile[1] ... assigned=40.000
  -> remaining=10.000 idle_count=0
```

## Hand-derived expectations, before the implementation ran

The derivation column uses only the ticket rules and v3 lines above. The
expected values were written into the red test commit before any green code
existed.

| Vector | Derivation | Expected |
| --- | --- | --- |
| A1 | available = 100 - 0 - (2+3) = 95; budget = 95 + (2+3) = 100; order [1,0]; min P1 5 (spend 2), P0 10 (spend 8), budget 90; need P1 40 (spend 35), P0 50 (spend 40), budget 15; total 90 <= 100.01; real != 0 so no idle hits | [50, 40], remaining 10, idle 0 |
| A2 | available = 10; budget = 10; min P0 6, P1 gap 6 > 4 so P1 = 0 and its old 0 stays in budget; need P0 gap 4 <= 4 so P0 = 10, P1 gap 10 does not fit | [10, 0], remaining 0, idle 0 |
| A2b | order [0,1]; budget 10; min 0 so no minimum fill; need P0 gap 6 fits (budget 4), P1 gap 8 does not; reversed order would give [0, 8] | [6, 0], remaining 4 |
| A2c | available = 14 - 3 = 11; budget = 11 + 3 = 14; order [0,1,2]; min all three 5 (spend 12, budget 2); need P0 6 (budget 1), P1 6 (budget 0), P2 gap 1 does not fit; total 17 > 14.01; trim P1 to 5 (16), P0 to 5 (15); pause P2 to 0 (10) | [5, 5, 0], remaining 4 |
| A3 | available = 100 - 110 = 0 clamped; no min or need change; total 110 > 100.01; tail P1 60 > 50 -> 50, total 100 | [50, 50], remaining 0 |
| A3b | total 120 > 100.01; tail-first trims P1 30 -> 10 and stops at total 100; a head-first trim would stop at [50, 30] | [90, 10], remaining 0 |
| A4 | total 12 > 10.01; no pile is above min; pause walks the tail and sets P1 6 -> 0, total 6 | [6, 0], remaining 4 |
| A5 | limit 24; available 24; min both 7 (budget 10); need gaps 43 do not fit; total2 14; idle 10 > 7, so both idle piles take 7 and idle is not decremented | [7, 7], remaining 10, idle 2 |
| A5t | the ticket's literal limit 100; min both 7, budget 86; need gaps 43 fit, so both are 50; total2 100; idle 0; step 7 sets both to 0 because 0 > 7 is false | [0, 0], remaining 100, idle 2 |
| A5b | limit 14; min 7 (budget 7); total2 7; idle 7; v3 strict `idle > min` is false, so the pile is set to 0 | [0], remaining 14, idle 1 |
| A6 | available = 64 - 20 - 40 = 4; P3 min gap 1 fits; total 61; total2 = 20 + 5 + 30 + 10 + 1 = 66; idle 0; the offline pile keeps 5, P3 is set to 0 | [5, 30, 10, 0], remaining 4, idle 1 |

A1 note: the ticket's numbers are unchanged. A2's times are chosen as 20 and
10 so pile 0 leads, matching the ticket text. A3's insertions equal min so
the trim vector is isolated. A4's equal times pin the index tie-break.

## Property test (A9)

10,000 deterministic cases with a fixed xorshift64 seed. Counts include 0, 1
and 30 piles (every 991st, 997th and 1000th case) and random 0..30
otherwise. Values mix boundary constants, random reals, negative needs,
frequent time ties, and offline totals above the limit. Per case the test
asserts, with an independent model that uses selection sort and separately
written stages:

- OK status on both calls, bit-identical assigned values, remaining and
  idle_count (determinism on fresh copies of the input),
- exact agreement with the model's assigned values, remaining and idle_count,
- every non-assigned field unchanged, and invalid or offline piles keep their
  input assigned,
- assigned finite and non-negative, remaining non-negative and equal to
  `max(limit - offline_total - sum(assigned valid && !offline), 0)`,
- `idle_count <= count`.

Result: `A9 property cases=10000 failing_cases=0 failures=0`.

## Guards (A11)

Final run on the committed tree, all rc=0:

| Guard | rc | Final line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `/tmp/p5-03c-ev-alloc-base-verify/final-guard-*.log`. The earlier run on
the same source is in `guard-*.log`, also rc=0.

## Mutations (A10)

Each mutation was written into the committed source, built, run red, then
restored with `git checkout -- cmd/iems/iems_ev_alloc_base.c`, rebuilt and
run green. Every mutant run was a direct run with a non-zero rc; every
restored run was 15/15 green with 0 property counterexamples. Patches are the
exact `git diff` of the mutation. Logs use the `mutation-<letter>-` prefix in
`/tmp/p5-03c-ev-alloc-base-verify/`.

| # | Mutation | Patch | Red tests | Property counterexamples |
| --- | --- | --- | --- | --- |
| a | minimum fill drops the old assigned from the budget | `mutation-a-min-budget-drops-old.patch` | A2c, A9 | 1673 cases |
| b | need fill walks the order backwards | `mutation-b-need-fill-reversed.patch` | A2b, A9 | 113 cases |
| c | trim-to-min walks from the head | `mutation-c-trim-from-head.patch` | A3b, A9 | 638 cases |
| d | pause leaves assigned alone | `mutation-d-pause-keeps-assigned.patch` | A2c, A4, A9 | 6171 cases |
| e | idle pool decremented after each pile | `mutation-e-idle-decrements.patch` | A5, A9 | 42 cases |
| f | charge-time order ascending | `mutation-f-sort-ascending.patch` | A2, A2b, A2c, A3b, A9 | 2193 cases |

The ticket's claimed hits for these mutations do not all hold against its
A1-A5 as written:

- (a) A1 stays [50, 40]: budget 95 still covers every gap, so the old-value
  term is not observable there. A2c makes it observable.
- (b) A2 stays [10, 0] under a reversed need walk: only one pile's gap fits
  the remaining 4 either way. A2b makes the order observable.
- (c) A3 stays [50, 50] under a head-first trim: only pile 1 is above min, so
  both directions trim it. A3b has two different above-min piles.
- (e) A5 with limit 100 never sees a non-zero idle pool, because steps 4-5
  fill both piles to need 50. A decrement changes nothing. A5 uses limit 24,
  where the pool is 10 and the second pile would be zeroed by a decrement.

Mutation f does turn A2 red because A2's 20/10 times make the walk order
observable; A1 alone would not.

## Deviations, choices and residuals

- Ticket A5 is arithmetically inconsistent with its own rules and v3. With
  limit=100, min=7, need=50 and in=0, rule 4 makes both piles 7, rule 5 makes
  both 50 (budget 86 and 43), so total2 is 100 and step 7 sees idle 0 and
  writes 0, not 7. The stated intermediate "total2=0, idle=100" would require
  steps 4-5 to skip valid piles with need 50, which neither the ticket rules
  nor v3 do. A5 therefore uses limit=24 to reproduce the intended [7, 7] and
  the no-decrement behavior, and A5t pins the literal input's spec-derived
  [0, 0] with remaining 100. The verifier must decide whether to correct the
  ticket text or the intent.
- The red commit's A5t assertion first expected remaining 0, another
  arithmetic slip (step 7 zeroes the piles, so the post-call sum is 0). The
  green commit corrected the test to 100; the implementation was already
  correct and the independent model agreed.
- The idle step does not decrement `idle` (v3 fact). Several idle piles can
  each take min, and the resulting sum can exceed the limit. A5 pins it.
- The idle loop uses `i < count`; v3's `i <= num` is a deliberate
  out-of-bounds read not copied. A7 pins the last pile and count 31.
- A pile that fails the minimum fill is set to 0 and its old assigned stays
  in the budget (v3 fact). The header documents it; A2 shows the zeroed pile
  and the later need fill using the remaining budget.
- Step 7's total2 sums every valid pile, offline included (v3 fact). A6
  chooses limit 64 so excluding the offline assigned would flip the idle
  pool from 0 to 3 and change P3 from 0 to 1.
- BAD_CONFIG leaves the piles untouched and zeroes the outputs. It rejects
  NULL io or piles, count above 30, non-finite limit/offline/need/rated/min/
  assigned/real, and negative limit/offline/min/rated/assigned/real. Negative
  finite need is legal per ticket rule 9 and is pinned in the legal-edge
  test. count 0 with a non-NULL piles pointer is OK.
- Tie-break is ascending original index on equal charge time, per ticket rule
  2; v3's qsort is unstable. This is the documented reproducibility
  deviation, shared with the FCFS slice.
- Stage counters are printed by the independent test model. The public API
  exposes only assigned, remaining and idle_count, per the ticket data shape.
  Counters are evidence, not asserted behavior.
- Diff size is 1166 added lines (header 106, source 156, CMake 4, tests 900),
  above the ticket's under-450 expectation. The test oracle, the per-pile
  logging and the bad-config table account for it; no gate enforces the
  number.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN/
  TSAN, v3 trace parity, coordinator/app wiring, FCFS or average arms.
- AGENTS.md independent-expectation rule: the table above was written before
  the green implementation. A verifier should still independently derive one
  vector, for example A1 [50, 40] / remaining 10 or A4 [6, 0] / remaining 4,
  from the ticket and `evhub_management.c:95-260`.
