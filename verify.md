# P5-03c slice EV-alloc-plan verify: strategy-selected pipeline (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-alloc-plan/wt`, branch
`worktree-P5-03c-ev-alloc-plan`, base `integration-night-2026-11-27`
`5a03dce5` (integration merge of follow-need `d8a70d93`). Not pushed, not
merged. The four migrated sub-modules are byte-identical to the base
(`git diff 5a03dce5..HEAD -- cmd/iems/iems_ev_alloc_{fcfs,avg,base,follow_need}.{c,h}`
is empty). New code files: `cmd/iems/iems_ev_alloc_plan.h`,
`cmd/iems/iems_ev_alloc_plan.c`, `tests/test_iems_ev_alloc_plan.c`, plus one
source line in `cmd/iems/CMakeLists.txt` and one test registration in
`tests/CMakeLists.txt`.

- Red `d6a3f731`: contract header, a stub returning OK without writing, the
  A1-A7 tests including the 10k property case, and both CMake registrations.
  Focused ctest rc=8, 8/8 tests fail.
- Green `8982110c`: the pipeline implementation. Focused ctest rc=0, 8/8
  tests pass, five guards rc=0.

## Goal

Replace the caller-side strategy assembly with one pure
`iems_ev_alloc_plan(io)` that selects FCFS, weighted average or FOLLOW_NEED,
runs the v3 `do_power_assign` order over the already-migrated pure modules,
runs base only for FCFS/AVG, and propagates any sub-module BAD_CONFIG with
zeroed outputs and untouched piles.

## Strategy mapping (fixed by ticket rule 3 and v3:789-833)

| strategy | first module | base | remaining source | idle_count | no_weight |
| --- | --- | --- | --- | --- | --- |
| `IEMS_EV_PLAN_FCFS` | `iems_ev_alloc_fcfs` | runs | base output | base output | false |
| `IEMS_EV_PLAN_AVG` | `iems_ev_alloc_avg` (weight + first pass) | runs | base output | base output | avg output |
| `IEMS_EV_PLAN_FOLLOW_NEED` | `iems_ev_alloc_follow_need` | never runs | `max(limit - offline_total - sum assigned(valid && !offline), 0)` | 0 | false |

v3:825 reaches `useAvailablePower`/`powerValidate`/`idleChargerPowerAssign`
only when `strategy != NULL`, which FOLLOW_NEED never sets (v3:813-820).
A3 and mutation (b) pin that omission.

## Independent hand calculations

Expected values come from the ticket five-column spec and v3, not from the
implementation output. The same calculations are written in the test header.

### A1 FCFS then base

Input: limit 100, offline 0. Pile 0 need 10, rated 5, min 2, real 5, time 20.
Pile 1 has the same values with time 10. FCFS order is pile 0 then pile 1.

- FCFS: power = min(need 10, rated 5) = 5 for each pile. Assigned [5, 5].
  Remainder 100 - 5 - 5 = 90. The ticket line says 95, but its own base
  availability 90 and final remainder 80 agree with 90; see deviations.
- Base available = 100 - 0 - (5 + 5) = 90. Budget = 90 + 0 because neither
  assigned is below min 2.
- Minimum fill does nothing. Need fill in order gives each pile the 5 kW gap.
  Budget 90 -> 85 -> 80, assigned [10, 10].
- Over-limit total 20 <= 100.01. Idle fill has no hit because real 5 != 0.
- Final [10, 10], remaining 100 - 20 = 80, idle 0, no_weight false.

### A2 AVG then base

Input: the avg A1 vector. Pile 0 need 10, rated 20, min 1, real 5, time 10.
Pile 1 need 30, rated 40, min 2, real 5, time 30. Limit 100, offline 0.

- charging_count 2, total_need 40, avg_demand 20, avg_rated 30, all_time 40.
- w0 = 1 + 2*(10/20) + 0.8*(20/30) + 1.5*(10/40) + 2.5*min(1, 10/20)
  = 4.158333333.
- w1 = 1 + 2*(30/20) + 0.8*(40/30) + 1.5*(30/40) + 2.5*(30/40)
  = 8.066666667. total_weight 12.225.
- power_remain stays 100. Share 0 = 100*(4.158333333/12.225) = 34.01, capped
  at need 10. Share 1 = 65.99, capped at need 30. First pass [10, 30],
  remaining 100 - 40 = 60.
- Base available 60, budget 60, no assigned below min, no assigned below need.
  Total 40 <= 100.01, real 5 has no idle hit.
- Final [10, 30], remaining 60, idle 0, no_weight false.

### A3 FOLLOW_NEED does not run base

Input: limit 100, offline 0. Pile 0 need 1, rated 100, min 5, real 5, time 20.
Pile 1 need 99, rated 100, min 1, real 5, time 10.

- total_need 1 + 99 = 100. Pile 0 share = 100*(1/100) = 1 < min 5, so the
  follow-need rule writes 0. Pile 1 share = 100*(99/100) = 99, not above
  rated 100 and not below min 1, so it keeps 99.
- Base is skipped. Final [0, 99], remaining 100 - 99 = 1, idle 0,
  no_weight false.
- Counterfactual base if the omission were broken. Available 1, budget 1.
  Minimum fill cannot cover the 5 kW gap and clears pile 0. Need fill covers
  the 1 kW need gap and raises pile 0 to 1. A3 therefore fails under
  mutation (b), which is exactly the ticket intent.
- The literal one-pile reading (limit 100, need 1, min 5) cannot produce a
  below-min share. Ratio 1 gives power 100, and the rated cap is an `else if`
  that skips the min branch (v3:748-755). The ticket's `power1<min->0`
  requires total_need 100, hence pile 1. See deviations.

### A4 FOLLOW_NEED idle minimum

Input: limit 100, offline 20. One online pile need 0, rated 10, min 5, real 0.

- total_need 0, so the ratio condition is false and the idle branch writes
  min 5. Base is skipped. Final [5], remaining 100 - 20 - 5 = 75, idle 0,
  no_weight false.
- If base ran, it would report idle_count 1 for the real-power-0 pile.

### A5 strategy selection on one table

Input: limit 60, offline 0. Both piles need 100, rated 200, min 1, real 5,
times 10 and 20.

- FCFS: pile 1 (time 20) takes min(need 100, rated 200) = 100, capped by
  remain 60, so assigned 60. Pile 0 gets 0. Base available 0, budget 0, no
  fill, total 60, no idle hit. Final [0, 60], remaining 0.
- AVG: total_need 200, avg_demand 100, avg_rated 200, all_time 30.
  w0 = 1 + 2 + 0.8 + 1.5*(10/30) + 2.5*0.5 = 5.55.
  w1 = 1 + 2 + 0.8 + 1.5*(30/30) + 2.5*0.5 = 6.05. total 11.6.
  Shares 60*5.55/11.6 = 28.706896552 and 60*6.05/11.6 = 31.293103448.
  Base does not change them. Final [28.706896552, 31.293103448], remaining 0.
- FOLLOW_NEED: each ratio 0.5, power 30, rated 200, min 1. Final [30, 30],
  remaining 0, no base.
- idle 0 and no_weight false for all three.

### A6 and A7

A6 covers NULL io/piles/assigned, count 31, strategy 3 and -1, NaN/inf/negative
limit, negative offline, NaN/negative need, negative rated, NaN min, negative
and inf real power, and negative charge times. Every case returns BAD_CONFIG,
zeroes min(count, 30) assigned entries, zeroes remaining/idle/no_weight,
and leaves the pile array byte-identical. Count 31 leaves assigned[30] at its
sentinel. A6b pins count 0 with a non-NULL piles/assigned pair as legal:
remaining 70 (limit 100, offline 30), idle 0, no_weight true only for AVG.

The plan's post-validation sub-module BAD_CONFIG propagation checks are
defensive and unreachable for any input that passes `plan_valid`. A 500k
valid-input differential found 0 sub-module rejections, and removing every
propagation check leaves the suite 8/8 green. The checks stay as defense;
this suite does not exercise them and no invariant claims they are tested.

A7 generates 10,000 deterministic groups with strategy uniform over the three
values, count in {0, 1, 30}, and fields including 0, subnormal/tiny, ties and
offline/invalid piles. Each case must match a separately written direct
composition of the same sub-modules in the same order, and must hold the
invariants: finite non-negative assigned, finite non-negative remaining,
no_weight false for non-AVG, idle_count 0 for FOLLOW_NEED, zeroed outputs on
BAD_CONFIG, and unchanged piles. Result 0 failing cases, 0 violations. The
oracle reuses the four sub-modules, so it is a composition oracle and is not
independent of sub-module semantics. Generated cases are all valid inputs;
A7's BAD_CONFIG branch is never entered.

## Acceptance commands and raw outputs

Configure and build once from the worktree:

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_alloc_plan -j"$(nproc)"
```

Baseline and treatment use the same focused command
(`/tmp/p5-03c-ev-alloc-plan-verify/verify-{baseline,treatment}-ctest.log`):

```
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_ev_alloc_plan' --output-on-failure
```

Baseline `d6a3f731` (stub):

```
The following tests FAILED:
	164 - test_iems_ev_alloc_plan (Failed)
Errors while running CTest
rc=8
```

Treatment `8982110c`:

```
1/1 Test #164: test_iems_ev_alloc_plan ..........   Passed    0.02 sec
100% tests passed, 0 tests failed out of 1
rc=0
```

Direct treatment run (`/tmp/p5-03c-ev-alloc-plan-verify/green-run.log`):

```
[==========] tests: Running 8 test(s).
[ RUN      ] test_a1_fcfs_then_base
A1 strategy=FCFS count=2 limit=100 offline=0
  first_pass(status=0 no_weight=0)=[5, 5] base=ran
  status=0 remaining=80 idle=0 no_weight=0 final=[10, 10]
[       OK ] test_a1_fcfs_then_base
[ RUN      ] test_a2_avg_then_base
A2 strategy=AVG count=2 limit=100 offline=0
  first_pass(status=0 no_weight=0)=[10, 30] base=ran
  status=0 remaining=60 idle=0 no_weight=0 final=[10, 30]
[       OK ] test_a2_avg_then_base
[ RUN      ] test_a3_follow_need_skips_base
A3 strategy=FOLLOW_NEED count=2 limit=100 offline=0
  first_pass(status=0 no_weight=0)=[0, 99] base=skipped
  status=0 remaining=1 idle=0 no_weight=0 final=[0, 99]
[       OK ] test_a3_follow_need_skips_base
[ RUN      ] test_a4_follow_need_idle_min
A4 strategy=FOLLOW_NEED count=1 limit=100 offline=20
  first_pass(status=0 no_weight=0)=[5] base=skipped
  status=0 remaining=75 idle=0 no_weight=0 final=[5]
[       OK ] test_a4_follow_need_idle_min
[ RUN      ] test_a5_strategy_selection
A5 FCFS strategy=FCFS count=2 limit=60 offline=0
  first_pass(status=0 no_weight=0)=[0, 60] base=ran
  status=0 remaining=0 idle=0 no_weight=0 final=[0, 60]
A5 AVG strategy=AVG count=2 limit=60 offline=0
  first_pass(status=0 no_weight=0)=[28.7069, 31.2931] base=ran
  status=0 remaining=0 idle=0 no_weight=0 final=[28.7068965517, 31.2931034483]
A5 FOLLOW_NEED strategy=FOLLOW_NEED count=2 limit=60 offline=0
  first_pass(status=0 no_weight=0)=[30, 30] base=skipped
  status=0 remaining=0 idle=0 no_weight=0 final=[30, 30]
[       OK ] test_a5_strategy_selection
[ RUN      ] test_a6_bad_config
A6 NULL io -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 NULL piles -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 NULL assigned -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 count 31 -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 strategy 3 -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 strategy -1 -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 NaN limit -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 inf limit -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative limit -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative offline -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 NaN need -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative need -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative rated -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 NaN min -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative real power -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 inf real power -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative time A -> BAD_CONFIG, outputs zeroed, piles unchanged
A6 negative time B -> BAD_CONFIG, outputs zeroed, piles unchanged
[       OK ] test_a6_bad_config
[ RUN      ] test_a6b_empty_table_ok
A6b empty strategy=FCFS count=0 limit=100 offline=30
  first_pass(status=0 no_weight=0)=[] base=ran
  status=0 remaining=70 idle=0 no_weight=0 final=[]
A6b empty strategy=AVG count=0 limit=100 offline=30
  first_pass(status=0 no_weight=1)=[] base=ran
  status=0 remaining=70 idle=0 no_weight=1 final=[]
A6b empty strategy=FOLLOW_NEED count=0 limit=100 offline=30
  first_pass(status=0 no_weight=0)=[] base=skipped
  status=0 remaining=70 idle=0 no_weight=0 final=[]
[       OK ] test_a6b_empty_table_ok
[ RUN      ] test_a7_property_10k
A7 property cases=10000 failing_cases=0 failures=0
[       OK ] test_a7_property_10k
[==========] tests: 8 test(s) run.
[  PASSED  ] 8 test(s).
```

`/verify` verdict: VERIFIED. Baseline rc=8, treatment rc=0, same command,
raw artifacts kept.

## Mutations

Each mutation was applied to `cmd/iems/iems_ev_alloc_plan.c`, rebuilt, run,
then reverted with `git checkout` and rerun green. Artifacts are
`/tmp/p5-03c-ev-alloc-plan-verify/mutation-{a,b,c,d,e}.log` with the diff,
the red run lines and the restored run.

| id | mutation | red tests | red rc | restored |
| --- | --- | --- | --- | --- |
| a | FCFS returns without running base | A1, A5, A6b, A7 | 4 | 8/8 green, rc 0 |
| b | FOLLOW_NEED also runs base | A3, A7 | 2 | 8/8 green, rc 0 |
| c | AVG io.no_weight is not passed through | A2, A5, A6b, A7 | 4 | 8/8 green, rc 0 |
| d | base receives 0 instead of the first pass | A5, A7 | 2 | 8/8 green, rc 0 |
| e | FOLLOW_NEED dispatch falls through to FCFS | A3, A4, A5, A7 | 4 | 8/8 green, rc 0 |

Mutation (d) differs from the ticket's predicted A1 red. A1 is insensitive
because zeroing its first pass raises base availability from 90 to 100, and
the need fill needs only 20, so it reconstructs [10, 10]/80 identically.
A5's FCFS [0, 60] becomes [1, 1], so the mutation is still caught. See
deviations.

## Interrogation follow-up (2026-11-28)

An independent differential of 500k valid and 200k invalid inputs found 0
behavior mismatches. It also found that no input passing `plan_valid` reaches
a sub-module BAD_CONFIG (0 hits). The propagation checks are therefore
defensive and unreachable for post-validation inputs, and removing every one
of them leaves 8/8 green. They stay in the code as defense, and the ticket
invariant is amended to say so. A7's oracle reuses the same four sub-modules,
so it is a composition oracle, not independent of sub-module semantics, and
its BAD_CONFIG branch is never generated.

## Guards

All run from the worktree with `python3 ci/scripts/<name>.py --root .`
(logs `/tmp/p5-03c-ev-alloc-plan-verify/guard-<name>.log`).

| guard | rc | last line |
| --- | --- | --- |
| check_no_dynamic_memory | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null | 0 | No violations. |
| check_component_boundary | 0 | clean. Baseline owners: none |
| check_plane_isolation | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

## Deviations from the ticket

1. `tests/CMakeLists.txt:480` at base `5a03dce5` contains
   `...iems_app_lib)add_edge_test(test_iems_ev_phase ...)` on one line,
   a merge artifact. CMake configure fails with `Parse error. Expected a
   newline, got identifier with text "add_edge_test"`. The slice splits it
   into two lines so any build can configure. This is the only deletion in
   the diff and is outside the new pipeline.
2. The ticket A1 line says the FCFS remainder is 95. Two piles each assigned
   5 leave 90. The ticket's own base availability 90 and final remainder 80
   are consistent with 90, and the expected final values are unchanged.
3. The ticket A3 literal vector (limit 100, need 1, min 5) cannot yield a
   share of 1 with one online pile. Ratio 1 gives power 100, and the rated
   cap is an `else if` that skips the min branch, so rated 1 yields 1 and a
   larger rated yields 100. A3 uses the reading implied by `power1<min->0`: a
   second online pile with need 99 makes total_need 100. The observed pile
   still has need 1/min 5, its output is 0, and base would raise it to 1.
4. Mutation (d) reddens A5/A7 rather than the ticket's A1, as explained
   above. The mutation still proves base consumes the first-pass assigned.
5. Mutation (c) reddens A2, A5, A6b and A7, not A6. A6's cases fail
   `plan_valid` before the AVG module runs, and the plan's reject path zeroes
   `no_weight` independently, so dropping the AVG pass-through cannot change
   A6. The ticket A8 text is corrected accordingly.
6. The ticket A8 (e) wording "strategy enum defaults to FCFS" is vacuous as
   written. `plan_valid` rejects any strategy outside the enum before dispatch,
   so a bad enum never reaches a FCFS default. The meaningful substitute used
   here is a valid FOLLOW_NEED dispatched to FCFS, which reddens A3, A4, A5
   and A7. The ticket A8 text is corrected accordingly.
7. The implementation diff is 1,019 inserted lines, above the ticket's
   expected under 400. The test file is 730 lines, dominated by the A6
   trigger matrix and the 10k direct-composition property oracle. No gate
   enforces the line expectation.

# P5-03c slice EV-alloc-follow-need verify: pure v3 ratio allocation (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-alloc-follow-need/wt`, branch
`worktree-P5-03c-ev-alloc-follow-need`, base `integration-night-2026-11-27`
`b51a4c38`. Not pushed, not merged. New files only: the module header and
source, the test, one registration line in each of the two CMakeLists, and
this verify file.

- Red commit `33ba472a`: contract header, stub returning OK without writing,
  A1-A8 tests including the 10k property case, both CMake registrations.
- Green commit `20032fec`: the FOLLOW_NEED implementation.
- Style commit `6019c5f0`: clang-format only; direct run 9/9 green after it.

## Goal

Migrate the FOLLOW_NEED arm of live v3
`src/ems/evhub_management.c` into one pure
`iems_ev_alloc_follow_need(io)` that shares a site limit by each online
pile's live need, caps at rated power, zeroes a share below minimum, and gives
an idle or non-allocatable pile its minimum. The base three stages, strategy
selection, IO, device writes, threads and the coordinator stay out.

## Live v3 source and mapping

`/home/edge/iems_v3/src/ems/evhub_management.c`:

- `:737-771` `assign_dc_charger_power_by_ratio`: the strategy migrated here.
- `:742` the loop allocates only `valid && offline == false` piles.
- `:744` the ratio condition uses `need_power > 0 && power_limit > 0 &&
  total_PCU_need_power > 0`. The total is a cached context field; the ticket
  replaces it with a live sum over the participating piles.
- `:746-747` `ratio = need / total`, then `power = ratio * limit` (divide
  first, so `ratio <= 1`).
- `:748-755` `power > rated` caps at rated; else `power < min` writes
  `MIN_CHARGER_SET_POWER`; else keeps power. `MIN_CHARGER_SET_POWER` is
  `0.0f` (`evhub_management.h:13`), so a below-min share writes 0.
- `:763-768` the else branch (need 0, limit 0 or total 0) writes `min_power`.
- `:789-833` `do_power_assign` calls the base stages only for FCFS and
  weighted average (`strategy != NULL`); FOLLOW_NEED returns after the ratio
  call at `:820`, so no base pass runs. EdgeC keeps that omission.

## Data shape

`iems_ev_need_pile_t` carries `valid`, `offline`, `need_kw`, `rated_kw` and
`min_kw`. `iems_ev_alloc_need_io_t` carries the read-only pile array, count,
`limit_kw` and the caller-owned `assigned_kw` output. `IEMS_EV_NEED_MAX_PILES`
is 30, from `docs/design/strategy-classification.tsv` `ev_allocation`: 120
points/cycle at 2 reads + 2 writes per pile, at most 30 piles.

The function is pure: no IO, clock, globals or allocation. Tests print the
inputs, `total_need`, each ratio, raw power and final assignment.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-alloc-follow-need/wt`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_alloc_follow_need -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_alloc_follow_need' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_alloc_follow_need

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

### Red first (`33ba472a`, stub returns OK and writes nothing)

Configure rc=0, build rc=0. Direct run rc=9, all 9 tests fail; focused ctest
rc=8:

```
A8 property cases=10000 failing_cases=9664 failures=355626
[==========] tests: 9 test(s) run.
[  PASSED  ] 0 test(s).
 9 FAILED TEST(S)
```

The 336 property cases that pass are count-0 groups, where there is no output
to disagree. Raw: `/tmp/p5-03c-ev-alloc-follow-need-verify/red-configure.log`,
`red-build.log`, `red-direct.log`, `red-ctest.log`.

### Green (`20032fec`, style rerun at `6019c5f0`)

Direct run rc=0 and focused ctest rc=0, 9/9 green:

```
A8 property cases=10000 failing_cases=0 failures=0
[==========] tests: 9 test(s) run.
[  PASSED  ] 9 test(s).

1/1 Test #161: test_iems_ev_alloc_follow_need ...   Passed    0.01 sec
100% tests passed, 0 tests failed out of 1
```

Raw: `green-build.log`, `green-direct.log`, `green-ctest.log`,
`style-build.log`, `style-direct.log`, `final-direct.log`, `final-ctest.log`.
Every vector prints each pile in and out, for example A1:

```
A1 count=2 limit=100 total_need=40
  in pile[0] valid=1 offline=0 need=10 rated=50 min=0
  in pile[1] valid=1 offline=0 need=30 rated=20 min=0
  status=0
  out pile[0] ratio=0.25 power=25 assigned=25
  out pile[1] ratio=0.75 power=75 assigned=20
```

## Hand-derived expectations, before the implementation ran

Only the ticket rules and v3 lines above were used. A1-A8 literals were
written into the red test commit before any green code existed.

| Vector | Derivation | Expected |
| --- | --- | --- |
| A1 | total 10+30 = 40; P0 100*(10/40) = 25, rated 50, min 0; P1 100*(30/40) = 75 > rated 20 | [25, 20] |
| A2 | total 1+99 = 100; P0 100*(1/100) = 1 < min 5 so 0; P1 100*(99/100) = 99, rated 1000 | [0, 99] |
| A3a | need 0 makes the condition false, idle branch gives min | [5] |
| A3b | limit 0 makes the condition false, idle branch gives min | [5] |
| A3c | total 0 makes the condition false, each idle pile gets its own min | [5, 7] |
| A4 | total 90+10 = 100; P0 200*0.9 = 180 > rated 50; P1 200*0.1 = 20, rated 100 | [50, 20] |
| A5 | total counts only the online need 10; P0 100*1 = 100 > rated 50; offline and invalid piles are 0. Including the offline need would give 100*10/70 = 14.285714 | [50, 0, 0] |
| A6a | need == total, so ratio 1 and power == limit 30 | [30] |
| A6b | power == rated 30, strict `>` does not change the value | [30] |
| A6c | power == min 30, strict `<` keeps 30 (a `<=` would write 0) | [30] |
| A7 | NULL io/piles/assigned, count 31, NaN/+Inf/negative limit/need/rated/min: BAD_CONFIG, outputs zeroed over min(count,30), piles untouched; count 30 legal, count 0 legal | status BAD_CONFIG, zeros |

A2 note: the ticket names pile 0 need 1 and `total_need=100`; one pile of
need 1 makes total 1, not 100. A second online pile of need 99 completes the
named total. Its own share, 99, is asserted too.

## Property test (A8)

10,000 deterministic cases with a fixed xorshift64 seed. Counts include 0, 1
and 30 piles (every 991st, 997th and 1000th case) and random 0..30 otherwise.
Values mix boundary constants, random reals, valid/offline flags and zero
limits. Per case the test asserts:

- OK status on both calls and bit-identical assigned output on fresh arrays,
- exact agreement with an independently written spec model,
- piles are not mutated,
- invalid or offline piles get exactly 0,
- participating piles are finite, non-negative and at most `max(rated, min)`,
- with need 0, limit 0 or total 0 the output is exactly `min`,
- otherwise the output is the spec branch: `limit*(need/total)` capped at
  rated, zeroed below min, kept in between.

Result: `A8 property cases=10000 failing_cases=0 failures=0`.

The model is a second implementation of the same spec. The hand vectors A1-A6
are the independent expectation; the model scales the checks to 10k inputs.

## Guards (A10)

Final run on the committed tree, all rc=0:

| Guard | rc | Final line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `/tmp/p5-03c-ev-alloc-follow-need-verify/guard-*.log`.

## Mutations (A9)

Each mutation was applied alone to `cmd/iems/iems_ev_alloc_follow_need.c`,
built, run red, then restored with
`git checkout -- cmd/iems/iems_ev_alloc_follow_need.c`, rebuilt and run
green. Every mutant run was a direct run with a non-zero rc; every restored
run was 9/9 green with 0 property counterexamples. Patch files are the exact
`git diff` of each mutation.

| # | Mutation | Patch | Red tests | Property counterexamples |
| --- | --- | --- | --- | --- |
| a | ratio uses `need / limit` instead of `need / total` | `mutation-a-ratio-need-limit.patch` | A1, A4, A5, A6, A8 | 6994 cases |
| b | rated cap removed | `mutation-b-drop-rated-cap.patch` | A1, A4, A5, A8 | 5923 cases |
| c | below-min writes `min` instead of 0 | `mutation-c-below-min-writes-min.patch` | A2, A8 | 6918 cases |
| d | idle branch writes 0 instead of `min` | `mutation-d-idle-zero.patch` | A3, A8 | 2709 cases |
| e | `total_need` includes offline piles | `mutation-e-total-includes-offline.patch` | A5, A8 | 4362 cases |

Raw: `mutation-<letter>-build.log`, `mutation-<letter>-run.log`,
`mutation-<letter>-restore-build.log`, `mutation-<letter>-restore-run.log`.
Mutant rc values were a=5, b=4, c=2, d=2, e=2; every restore run rc=0.

The ticket requires at least 3 mutations; all 5 named in A9 ran. The A9
mapping holds: (a) A1 red, (b) A1/A4 red, (c) A2 red, (d) A3 red, (e) A5
red.

## Deviations, choices and residuals

- The strategy does not run the base three stages. v3 reaches them only for
  FCFS and weighted average (`evhub_management.c:827-833`); the header and
  tests keep FOLLOW_NEED on the `:820` path alone.
- `total_need` is summed inside the function, not read from a cached field,
  per ticket rule 2. A5 pins the offline exclusion.
- Negative need is BAD_CONFIG, not the idle branch. v3 would treat `need <= 0`
  as idle, but ticket rule 5 rejects negative numeric input; the test suite
  pins the ticket, and a zero need still takes the idle branch.
- Count 0 with NULL `piles` is BAD_CONFIG because rule 5 rejects NULL piles
  without a count exception. Count 0 with non-NULL pointers is OK and writes
  nothing.
- The comparisons are strict in the ticket order: `power > rated`, else
  `power < min`. A6b/A6c pin the equality edges.
- A finite `total_need` can overflow to +inf for extreme legal doubles (for
  example thirty needs near `DBL_MAX`). The share then becomes 0 and the
  below-min branch writes 0 or the idle branch writes min; every output stays
  finite. The ticket sets no total-overflow rule, so none was added.
- Diff size is 756 added lines (header 76, source 74, tests 602, CMake 4),
  above the ticket's under-250 expectation. The A7 trigger table, per-pile
  logging and the 10k model account for it; no gate enforces the number.
- The style commit is clang-format output only. The focused suite was rerun
  green after it.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN/
  TSAN, v3 trace parity, coordinator/app wiring, FCFS/avg/base arms.
- AGENTS.md independent-expectation rule: A1-A8 were written before the green
  implementation. A verifier should still derive one vector independently,
  for example A1 [25, 20] or A4 [50, 20], from the ticket and
  `evhub_management.c:737-771`.
