# P5-03c-ev-cap verify: pure EV capacity cap and overload latch

Unit goal: add the pure module `iems_ev_capacity` with the v3 overload latch
and 5-second delayed cap (`min(max_discharge, bess_expected) + (bess_active ?
expansion_target : max_grid_limit)`), the strict grid comparison, request
clamping, clock-backwards handling, negative-cap floor, and a typed
decision/next_state. No pile allocation, BESS control, IO or config parsing.

Blast radius: `cmd/iems/iems_ev_capacity.{h,c}`,
`tests/test_iems_ev_capacity.c`, and the two CMake registrations. No existing
charging-pile or coordinator file is touched.

Base: `feat/iems` `58c2998b`. Branch `worktree-P5-03c-ev-cap`.

## Commits

- Red: `b2db9d154c44d9cef04d7f3bebe2673470fc33ee` (contract header, stub
  module, A1-A10 tests, both CMake registrations).
- Green: `242a8b6286f61205b34a93fc2701acd42197fa38` (implementation). The green
  commit also carries two test-only fixes: it relabels the per-case log field
  `cap` to `exp_cap` (the decision struct exposes no cap, so the printed value
  is the spec-derived expectation), and it fixes the A8 valid-after-bad case's
  expected `since` to the latched input `1234`, not `1000`.

## Expected values derived from the spec, not the implementation

Rule 5 of the ticket:

```
cap     = min(max_discharge_kw, bess_expected_kw)
          + (bess_active ? expansion_target_kw : max_grid_limit_kw)
cap     = max(cap, 0)
request = max(pile_request_kw, 0)
allowed = min(request, cap)
capped  = request > cap
```

Hand-computed goldens (cfg limit 1000, discharge 200, expansion 100,
delay 5000 unless stated):

| case | derivation | expected |
| --- | --- | --- |
| A1 grid=900 | 900 > 1000 false | OK, allowed 500, latch {false,0} |
| A1 grid=1000 | strict `>`, equality is not overload | OK, allowed 500, latch {false,0} |
| A2 now=1000 | false->true edge writes since=now | latch {true,1000}, OVERLOAD_LATCHED, allowed 500 |
| A2 now=3000 | 3000-1000=2000 < 5000, timer not refreshed | latch {true,1000}, OVERLOAD_LATCHED |
| A3 now=5999 | 5999-1000=4999 < 5000 | OVERLOAD_LATCHED, allowed 500 |
| A3 now=6000 | 6000-1000=5000 >= 5000; min(200,150)=150; 150+100 | cap=250, allowed 250, capped true, CAPPED |
| A3 delay=0 | 0 >= 0 on the first overload tick | cap=250 same tick, latch {true,1000} |
| A4 active=false | min(200,150)=150; 150+1000 | cap=1150; request 500 -> allowed 500, capped false; request 1200 -> allowed 1150, capped true |
| A5 grid<=1000 | non-overload branch | latch {false,0}, OK, allowed=max(request,0) |
| A6 request=250 | 250 > 250 false (strict) | allowed 250, capped false, CAPPED |
| A6 request=250.001 | 250.001 > 250 | allowed 250, capped true |
| A7 | min(-100,-50)=-100; -100+(-10)=-110; max(-110,0)=0; request 10 > 0 | cap=0, allowed 0, capped true |
| A8 | NULL cfg/in or any non-finite double | allowed 0, capped true, BAD_CONFIG, next_state==input state |
| A9 now=500, since=1000 | now < since, so the elapsed test is skipped | OVERLOAD_LATCHED, allowed 600, latch {true,1000} |

`reason` is `CAPPED` whenever the delay has elapsed, even when the request
already fits (A4 request 500: `capped=false`, `reason=CAPPED`).

## Independent derivation for the verifier

- A3 cap: `min(max_discharge 200, bess_expected 150) = 150`. BESS is
  expanding, so add `expansion_target 100`: `150 + 100 = 250`. Request 500 is
  above 250, so `allowed = min(500, 250) = 250` and `capped = 500 > 250`.
  At `now = 5999` the elapsed time is `5999 - 1000 = 4999 < 5000`, so the cap
  must not apply.
- A4 cap: BESS is not expanding, so add `max_grid_limit 1000`:
  `150 + 1000 = 1150`. Request 500 stays 500 with `capped=false`; request 1200
  clamps to 1150 with `capped=true`.

Both values are computed above from rule 5 alone, before reading
`iems_ev_capacity.c`.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON            # rc=0
```

Build with `-j2` because four cores are shared by three agents.

Red run (stub module, before the implementation):

```
$ cmake --build build --target test_iems_ev_capacity -j2     # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_capacity' --output-on-failure            # rc=8
[A1] ... allowed=0.000 cap=n/a capped=0 overload=0 reason=OK next={0,0}
[  ERROR   ] --- 0.00000000 != 500.00000000
[  FAILED  ] test_a1_not_overloaded
... (the same stub mismatch for A2-A9)
[A10] property 10k: capped=0 latched=0 backwards=0 violations bounds=9528
      capped=0 latch=5083 clear=0 reason=5083
[  FAILED  ] test_a10_invariants_random_10k
[  FAILED  ] tests: 10 test(s), listed below: ... all ten ...
0% tests passed, 1 tests failed out of 1
```

Raw logs: `/tmp/p5-03c-ev-cap-verify/red-build.log`,
`/tmp/p5-03c-ev-cap-verify/red-ctest.log`.

Green run (ticket acceptance command, after the implementation):

```
$ cmake --build build --target test_iems_ev_capacity -j2     # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_ev_capacity' --output-on-failure            # rc=0
1/1 Test #139: test_iems_ev_capacity ............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

Direct binary run: 10/10 cases passed, rc=0. Property line:

```
[A10] property 10k: capped=147 latched=5018 backwards=388 violations
      bounds=0 capped=0 latch=0 clear=0 reason=0
```

0 counterexamples for: `allowed` in `[0, max(request,0)]`, `allowed <= cap`
when capped, `capped` equal to `overload && elapsed && request > cap`, the
latch edge (since written only on false->true), the clear condition, and the
reason mapping. `backwards=388` ticks exercised `now < since`.

Raw logs: `/tmp/p5-03c-ev-cap-verify/final-build.log`,
`/tmp/p5-03c-ev-cap-verify/final-ctest.log`,
`/tmp/p5-03c-ev-cap-verify/final-test-output.log`,
`/tmp/p5-03c-ev-cap-verify/green-test-output.log`.

## Mutations (A11)

Applied to the green implementation, focused test rebuilt and run, then the
file restored with `git checkout --` and the green run repeated. Every
restore ended `100% tests passed, 0 tests failed out of 1`, rc=0.

| # | mutation | red result | logs |
| --- | --- | --- | --- |
| a | drop `now_ms - overload_since_ms >= overload_delay_ms`, cap at the latch tick | `test_a2_first_overload_latches` (allowed 250 vs 500, CAPPED vs OVERLOAD_LATCHED), `test_a3_delay_boundary` (5999 caps), `test_a10` (violations capped=3120, reason=4436); rc=8 | `mutation-a.log`, `mutation-a-restored.log` |
| b | cap always adds `expansion_target_kw`, ignoring `bess_active` | `test_a4_bess_inactive_cap` (allowed 250 vs 500), `test_a10` (bounds=77, capped=26); rc=8 | `mutation-b.log`, `mutation-b-restored.log` |
| c | keep the latch on a non-overload tick (drop the clear) | `test_a5_grid_fall_clears_latch` (overload 1 vs 0), `test_a10` (latch=4886, clear=4886); rc=8 | `mutation-c.log`, `mutation-c-restored.log` |
| d | grid comparison `>` -> `>=` | `test_a1_not_overloaded` (grid==limit latches), `test_a5_grid_fall_clears_latch` (grid==limit); rc=8 | `mutation-d.log`, `mutation-d-restored.log` |

Mutation d leaves A10 green because the random sampler never drew
`grid_kw == max_grid_limit_kw`; A1/A5 own the exact-boundary case.

## Guards (A12)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .      # rc=0
$ python3 ci/scripts/check_stack_usage.py --root .            # rc=0
$ python3 ci/scripts/check_alloc_null.py --root .             # rc=0
$ python3 ci/scripts/check_component_boundary.py --root .     # rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .        # rc=0
```

Last lines: `[ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt
item(s) remain pinned.`, `[STACK_USAGE_GUARD] No new violations. 0 tracked
debt item(s) remain pinned.`, `[ALLOC_NULL_GUARD] No violations.`,
`[COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none`,
`[PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain
pinned.` Raw logs: `/tmp/p5-03c-ev-cap-verify/guard-*.log`.

## Deviations and residuals

1. **A7 parenthetical arithmetic.** The ticket writes `max(-150 + -10, 0)`,
   but rule 5 and rule 8 say `min(max_discharge, bess_expected)`:
   `min(-100, -50) = -100`, not `-150`. The floor is 0 either way, so A7's
   asserted outputs (allowed 0, capped true) are unchanged. The implementation
   follows rule 5 (min). No operator action is needed; the ticket text could
   be corrected when convenient.

2. **Ticket contradiction on NULL `state`.** Rule 7 lists "cfg/state/input
   NULL" as invalid, while the data-shape paragraph says "`state` 可为 NULL
   (视为 `{false,0}`); `cfg`/`in` 为 NULL 返回 BAD_CONFIG". The implementation
   follows the specific data-shape sentence: NULL state evaluates as
   `{false,0}` and is not BAD_CONFIG; only NULL cfg/in or a non-finite double
   is BAD_CONFIG. The tests pin both sides (A2 "NULL state is zero", A8 "state
   NULL" with NULL cfg). Options the operator can pick: keep this reading
   (recommended, because the zero state is the natural unlatched state and
   rule 7's `next_state == input state` is undefined for a NULL state), or
   amend rule 7 to say cfg/in only, or make NULL state return BAD_CONFIG with
   `next_state = {false,0}`.

3. **`decision.overload` on BAD_CONFIG.** Rule 7 specifies only `next_state ==
   input state`. The module documents and pins `decision.overload ==
   next_state.overload`, so a caller reading either field sees the unchanged
   latch. This is a clarification, not a conflict.

4. **Diff size is 606 inserted lines** across five files (`iems_ev_capacity.c`
   67, `iems_ev_capacity.h` 94, `test_iems_ev_capacity.c` 440, two CMake
   lines). That exceeds the ticket's ~500-line `/interrogate` threshold before
   entering `feat/iems`; almost all of it is the required A1-A10 cases,
   per-case logs and the 10k property test. This branch is not merged; run
   `/interrogate` before merging if the operator keeps that gate.

5. **The 5000 ms default appears only as a test config value** (A2-A6). The
   module has no 5000 constant and no hardcoded delay in the comparison, per
   invariant 6; the caller supplies `overload_delay_ms`.

6. **The test log field is `exp_cap`, not `cap`.** `iems_ev_capacity_decision_t`
   exposes no cap, so the log prints the spec-derived expected cap and labels
   it as such; `allowed`, `capped`, `overload`, `reason` and `next` are the
   actual decision outputs.

7. `-DCOVERAGE=ON` emitted one `libgcov` timestamp warning when the red stub's
   `.gcda` met the first green build. Stale `.gcda` files were deleted before
   every recorded run; the final build log has zero warnings.

8. Not run, per the ticket and the parent brief: full ctest, arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push, no
   merge.

## Files

- `/tmp/iems-p5-03c-ev-cap/wt/cmd/iems/iems_ev_capacity.h` (new contract)
- `/tmp/iems-p5-03c-ev-cap/wt/cmd/iems/iems_ev_capacity.c` (new implementation)
- `/tmp/iems-p5-03c-ev-cap/wt/tests/test_iems_ev_capacity.c` (new tests)
- `/tmp/iems-p5-03c-ev-cap/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-ev-cap/wt/tests/CMakeLists.txt` (add test target)
