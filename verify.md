# P5-03c PF-overshoot verification (2026-11-27)

Unit goal: add the pure PF overshoot state behind
`iems_pf_overshoot_step`. `q_need = q_pcc - q_target`; when not skipping,
opposite signs against the previous `q_need` with `|prev|` strictly above 0.5
increment the count, the second increment resets it and reports standby, and
`prev` refreshes on every finite tick. The caller owns the `skip` lifecycle,
the target/PCC inputs and the RUNNING -> STANDBY transition. No IO, clock,
allocation or other PF file.

- Worktree `/tmp/iems-p5-03c-pf-overshoot/wt`, branch
  `worktree-P5-03c-pf-overshoot`
- Base `integration-night-2026-11-27` `2b0cd7eb`
- Red commit `507aaf7e` (test + stub, no counting and no prev refresh)
- Green commit `50be53f5` (implementation)

## Live v3 source of truth

`/home/edge/iems_v3/src/ems/strategy/strategy_pf_ctrl.c`, checked with `nl`:

- `:588-590` entering RUNNING: `skip_overshoot_check = 1`,
  `pf_overshoot_cnt = 0`, `q_need_prev = 0`
- `:809` soft-backoff path refreshes `q_need_prev = q_need`
- `:861-875` the check: non-skip, `q_need * q_need_prev < 0`,
  `fabs(q_need_prev) > PF_STEP_MIN_Q`; `pf_overshoot_cnt++`; at `>= 2` set
  STANDBY and reset the count
- `:876` normal path refreshes `q_need_prev = q_need`
- `:880` clears `skip_overshoot_check` after a successful dispatch
- `:30` `PF_STEP_MIN_Q` is `0.50`. The ticket's citations match this file
  exactly.

`q_need` itself is computed by the caller (`:193` in v3 uses
`q_pcc_filtered - q_target`); the module takes `q_target`/`q_pcc` and applies
the ticket's formula.

## Files

- Added `cmd/iems/iems_pf_overshoot.h`, `cmd/iems/iems_pf_overshoot.c`
- Added `tests/test_iems_pf_overshoot.c`
- `cmd/iems/CMakeLists.txt`: `iems_pf_overshoot.c` in `iems_app_lib`
- `tests/CMakeLists.txt`: `add_edge_test(test_iems_pf_overshoot ...)` with the
  `cmd/iems` include dir and `iems_app_lib` link, the same shape as the other
  PF tests
- No other PF file changed; `iems_pf_decision` and AGENTS.md untouched.
- Diff vs base: 430 insertions, 0 deletions (see deviation 1).

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-pf-overshoot/wt`. Build parallelism is
`-j2` per the unit brief. Raw logs are in `/tmp/p5-03c-pf-overshoot-verify/`.

```sh
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
configure rc=0                                   # configure.log

# red commit 507aaf7e (stub)
$ cmake --build build --target test_iems_pf_overshoot -j2
build rc=0                                       # build-red.log (462/462)
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
      -R 'test_iems_pf_overshoot' --output-on-failure
ctest rc=8                                       # red-ctest.log
[  FAILED  ] test_first_tick
[  FAILED  ] test_one_flip_counts
[  FAILED  ] test_two_flips_standby_and_restart
[  FAILED  ] test_magnitude_boundary
[  FAILED  ] test_skip_suppresses_count_only
[  FAILED  ] test_zero_is_not_a_flip
[  FAILED  ] test_property_10k
[  PASSED  ] 1 test(s).
0% tests passed, 1 tests failed out of 1
```

`test_bad_input_leaves_state` is the one red-commit pass: the stub already
returns the untouched state on the non-finite path, which is the whole A7
contract. The seven failures are behavioral: the stub reports
`q_need=0 counted=0` and never refreshes `prev`.

```sh
# green commit 50be53f5
$ cmake --build build --target test_iems_pf_overshoot -j2
build rc=0                                       # build-green.log
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
      -R 'test_iems_pf_overshoot' --output-on-failure
ctest rc=0                                       # green-ctest.log
100% tests passed, 0 tests failed out of 1
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_overshoot
direct rc=0, 8/8 passed                         # green-direct.log
[A8] property 10k: counted=2590 standby=1294 skip=1819 zero=1166 boundary=845
     counterexamples=0 | expect 0 counterexamples and every class > 0
```

Selected raw ticks from the green direct run:

```text
[A2b] q_target=3 q_pcc=2 skip=0 -> standby=0 count=1 q_need=-1 counted=1 | next count=1 prev=-1
[A3b] q_target=-2 q_pcc=0 skip=0 -> standby=1 count=0 q_need=2 counted=1 | next count=0 prev=2
[A3c] q_target=3 q_pcc=2 skip=0 -> standby=0 count=1 q_need=-1 counted=1 | next count=1 prev=-1
[A4a] q_target=1 q_pcc=0 skip=0 -> standby=0 count=0 q_need=-1 counted=0 | next count=0 prev=-1
[A4c] q_target=1 q_pcc=0 skip=0 -> standby=0 count=1 q_need=-1 counted=1 | next count=1 prev=-1
[A5a] q_target=3 q_pcc=2 skip=1 -> standby=0 count=1 q_need=-1 counted=0 | next count=1 prev=-1
[A5b] q_target=-3 q_pcc=0 skip=0 -> standby=1 count=0 q_need=3 counted=1 | next count=0 prev=3
[A6a] q_target=2 q_pcc=2 skip=0 -> standby=0 count=0 q_need=0 counted=0 | next count=0 prev=0
```

Five guards, all rc=0 (`/tmp/p5-03c-pf-overshoot-verify/guards.log`):

```text
check_no_dynamic_memory    rc=0  No new violations. 0 tracked debt item(s) remain pinned.
check_stack_usage          rc=0  No new violations. 0 tracked debt item(s) remain pinned.
check_alloc_null           rc=0  No violations.
check_component_boundary   rc=0  clean. Baseline owners: none
check_plane_isolation      rc=0  No new violations. 0 tracked debt item(s) remain pinned.
```

## Hand derivations (independent of the implementation)

- A1: `q_need = 3 - 0 = 3`, `prev = 0`. Product `3 * 0 = 0`, not `< 0`, so no
  count. `prev := 3`.
- A2: `q_need = 2 - 3 = -1`, `prev = 2`. Product `-1 * 2 = -2 < 0` and
  `|2| = 2 > 0.5`, so `count = 0 + 1 = 1`; `1 < 2`, no standby. `prev := -1`.
- A3: `q_need = 0 - (-2) = 2`, `prev = -1`. Product `2 * -1 = -2 < 0` and
  `|-1| = 1 > 0.5`, so `count = 1 + 1 = 2`; `2 >= 2`, so `count = 0`,
  `standby = true`. `prev := 2`. The next flip (`q_need = -1`) counts 1 again,
  which pins standby to the 1 -> 2 step.
- A4: `q_need = 0 - 1 = -1`. With `prev = 0.5`, the product `-0.5` is `< 0` but
  `0.5 > 0.5` is false, so no count. With `prev = 0.5001`, `0.5001 > 0.5` is
  true, so count 1. With `prev = -0.5` the same strict gate rejects it.
- A5: skip tick: `q_need = 2 - 3 = -1`, `prev = 2`; the flip and magnitude
  conditions hold but `skip` suppresses the count, so `count` stays 1;
  `prev := -1`. Next non-skip tick: `q_need = 0 - (-3) = 3`, `prev = -1`;
  `3 * -1 = -3 < 0`, `|-1| > 0.5`, so `count = 2 -> 0`, `standby = true`.
- A6: `q_need = 2 - 2 = 0`, `prev = 2`. Product `0 * 2 = 0`, not `< 0`, so no
  count; `prev := 0`.
- A7: a NULL state or a non-finite `q_target`/`q_pcc` returns before either
  field is written, so `count`/`prev` keep their input values and the result is
  `{standby=false, count=state?count:0, q_need=0, counted=false}`.

For the verifier: A3 is the value to derive independently. With `prev = -1` and
`q_need = +2`, the strict conditions are `(-1)(2) < 0` and `|-1| > 0.5`; the
second increment must report `standby=true` and `cross_count=0`, and the
following flip must count 1 again.

## Mutation results

Each mutation was applied to `cmd/iems/iems_pf_overshoot.c`, the focused target
rebuilt, ctest run, then `git checkout` restored the file and the green run
repeated. Every mutation build and run is logged.

| # | Mutation | Red tests (ctest rc=8) | restore |
| --- | --- | --- | --- |
| A | `fabs(prev) > 0.5` -> `>= 0.5` | `test_magnitude_boundary`, `test_property_10k` | rc=0 |
| B | `cross_count >= 2` -> `>= 3` | `test_two_flips_standby_and_restart`, `test_skip_suppresses_count_only`, `test_property_10k` | rc=0 |
| C | skip ignored (`(skip \|\| 1)` gate) | `test_skip_suppresses_count_only`, `test_property_10k` | rc=0 |
| D | `state->q_need_prev = q_need;` deleted | `test_first_tick`, `test_one_flip_counts`, `test_two_flips_standby_and_restart`, `test_magnitude_boundary`, `test_skip_suppresses_count_only`, `test_zero_is_not_a_flip`, `test_property_10k` | rc=0 |

Logs: `mutation-{a,b,c,d}-build.log`, `mutation-{a,b,c,d}-ctest.log`,
`mutation-{a,b,c,d}-restore-{build,ctest}.log`. A4 red under mutation A shows
`prev=0.5, q_need=-1 -> counted=1`, the exact strict-boundary regression.
Mutation D red includes A1/A2 as A9(d) requires. The working tree is clean and
the focused test green after every restore.

## Deviations from the ticket

1. **Diff size.** The ticket expects `diff < 300` lines; the unit is 430
   insertions (test 325, header 66, module 35, CMake 4). The test size is
   driven by the required A1-A8 cases, per-tick logging and the 10k property
   oracle. This is under AGENTS.md's ~500-line `/interrogate` trigger. Flagged
   to the batch owner; no code behavior is affected.
2. **None in semantics.** Every business rule, invariant, boundary and output
   field is implemented as specified; no ambiguous or contradictory rule was
   found.

## Residuals

- The module is pure and not wired to the coordinator/app; standby does not yet
  move PF state. Both are explicit non-goals for this slice.
- No v3 trace parity (P0-04a is a non-goal).
- `q_need = q_pcc - q_target` is computed from finite inputs, but two finite
  extremes near `DBL_MAX` could overflow to `+-inf`; the spec's non-finite guard
  covers inputs only, so such a value would be stored in `prev`. Physical kVAr
  values are nowhere near this range; left literal to the spec.
- The A8 oracle is a second transcription of the same five-column spec, not an
  independent implementation; the independent evidence is the hand-derived
  A1-A7 values above.
- Per the unit brief only the focused target and the five guards ran. No full
  ctest, ASAN, fanalyzer or arch gates. Nothing was pushed.
