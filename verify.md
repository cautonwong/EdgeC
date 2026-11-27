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
