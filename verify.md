# P5-03c slice PF-target verify: one pure target/band/q_need helper (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-pf-target/wt`, branch `worktree-P5-03c-pf-target`,
base `integration-night-2026-11-27` `8d48e1703f0e669342c80b603d8b08c6af87d4b0`.
Not pushed, not merged.

- Red commit `ccc19d90ba0af2980cd40eeeafa4c08a6af4f9af` (`ccc19d90`):
  `iems_pf_target_t` contract, `iems_pf_target_calculate()` stub returning
  all zeros, four new test functions (A1-A8), clang-format.
- Green commit `8ca6e580f861f6e798f9670be90d000eecc9768b` (`8ca6e580`):
  helper implementation and `iems_pf_evaluate()` taking the band and
  q_target from it.
- Evidence commit follows this file; it also fixes the one test comment that
  still quoted the pre-correction resolver floor. Worktree clean.

## Goal

Extract v3 `pf_calculate_target` (`src/ems/strategy/strategy_pf_ctrl.c:167-204`)
from `iems_pf_decision.c` into one public pure function so the decision and
the later RUNNING cycle/gate share one copy of the math. `iems_pf_evaluate()`
keeps its state machine, reasons and q_last hold exactly; only the source of
`q_target` and the in-band test changes. No new behavior.

## Live v3 source and formulas

`/home/edge/iems_v3/src/ems/strategy/strategy_pf_ctrl.c:167-204`:

```
p_abs   = |p_pcc_filtered|
sigma   = pf_target >= 0 ? +1 : -1
pf_abs  = clip(|pf_target|, 0.01, 1.0)
qt      = p_abs * tan(acos(pf_abs))
q_tol   = min(qt * 0.5, 0.30)
band    = [-qt, +qt]
q_edge  = qt - q_tol
q_al    = q_pcc_filtered * sigma
q_ref   = clip(q_al, -q_edge, +q_edge)
q_target= q_ref * sigma
q_need  = q_pcc_filtered - q_target
```

In-band in v3 `pf_check_deadband` is `q_al >= band_lo && q_al <= band_hi`.
The extraction keeps `resolve_pf_target` as the only fallback path
(non-finite -> +0.97; |pf_target| outside [0.8, 1.0] -> +/-0.97 with the sign
kept, ticket rule 2 as corrected on 2026-11-28). The helper's 0.01 lower clip
is a no-op after that resolver, so the decision arithmetic is unchanged.

## Expected values derived from the spec, not the implementation

Independent arithmetic run with Python `-I`, log
`/tmp/p5-03c-pf-target-verify/independent-values.log`:

```
$ python3 -I - <<'PY'
import math
qt95 = 100.0*math.tan(math.acos(0.95))
edge95 = qt95 - 0.30
p2qt = 2.0*math.tan(math.acos(0.95))
print(repr(qt95), repr(min(0.5*qt95,0.30)), repr(edge95), repr(40.0-edge95))
print(repr(p2qt), repr(0.5*p2qt), repr(min(0.5*p2qt,0.30)), repr(p2qt-min(0.5*p2qt,0.30)))
PY
A1/A2 qt(100,0.95) = 32.86841051788632
A1 q_tol = min(0.5*qt,0.30) = 0.3
A2 q_edge = qt - 0.30 = 32.56841051788632
A2 q_need = 40 - edge = 7.431589482113679
A3 q_need = -40 - (-edge) = -7.431589482113679
A4 p2qt(2,0.95) = 0.6573682103577264
A4 0.5*qt = 0.3286841051788632 vs 0.30 -> cap wins: True
A4 q_tol = 0.3
A4 q_edge = 0.3573682103577264
A5 qt(100,1.0) = 0.0
0.97 qt/edge = 25.062362435346852 24.76236243534685
```

Hand calculations for the ticket criteria:

| case | derivation | expected |
| --- | --- | --- |
| A1 | `100*tan(acos(0.95)) = 32.8684`; `min(16.4342, 0.30) = 0.30`; q=0 is the target | qt 32.8684, tol 0.30, band +/-32.8684, ref/target/need 0 |
| A2 | q_al=40 > edge `32.8684-0.30 = 32.5684`; ref clips to the edge; need `40-32.5684` | ref=target 32.5684, need 7.431589482113679 |
| A3 | pf_target<0 -> sigma=-1; q=-40 -> q_al=40; target `32.5684*-1`; need `-40-(-32.5684)` | sigma -1, target -32.5684, need -7.431589482113679 |
| A4 | P=2 -> qt `2*tan(acos(0.95)) = 0.657368`; `0.5*qt = 0.328684 > 0.30`, so the 0.30 cap wins; edge `0.657368-0.30` | qt 0.657368, tol 0.30, band +/-0.657368, edge 0.357368 |
| A5 | pf_target=1 -> acos(1)=0, tan(0)=0; edge 0; q=40 clips to 0 | qt=tol=ref=target=0, need 40 |
| A6 | NULL cfg/in, P NaN/Inf, Q NaN/-Inf -> invalid; pf_target NaN -> resolver +0.97, q=40 clips to 24.762362 | invalid all 0; NaN target: qt 25.062362, tol 0.30, ref=target 24.762362, need 15.237637564653148 |

The ticket's A4 parenthetical says `0.5*qt<0.3`; `0.5*0.657368 = 0.328684` is
greater than 0.30, so the parenthetical has the sign backwards. The listed
tol=0.30 and edge=0.357 conclusions are correct and are what the test pins.
Ticket rule 2 was corrected mid-run to the actual resolver band [0.8, 1.0];
the implementation and tests always used that resolver, and
`A6-resolver-0.5` pins `0.5 -> +0.97`.

## Build and focused tests

Configure (ticket command, rc=0, log `configure.log`):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
```

Red run against the stub, logs `red-build.log`, `red-run.log`, `red-ctest.log`:

```
$ cmake --build build --target test_iems_pf_decision -j4      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_decision
                                                              # rc=4
[==========] tests: 15 test(s) run.
[  PASSED  ] 11 test(s).
[  FAILED  ] tests: 4 test(s), listed below:
[  FAILED  ] test_target_formula_golden
[  FAILED  ] test_target_invalid
[  FAILED  ] test_target_decision_parity
[  FAILED  ] test_target_property_10k
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_decision' --output-on-failure              # rc=8
0% tests passed, 1 tests failed out of 1
```

The four new functions fail because the stub returns `valid=false` and zeros.
The 11 existing decision functions pass in red.

Green run, logs `green-build.log`, `green-run.log`, `green-ctest.log`,
`final-build.log`, `final-ctest.log`:

```
$ cmake --build build --target test_iems_pf_decision -j4      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_decision
                                                              # rc=0
[==========] tests: 15 test(s) run.
[  PASSED  ] 15 test(s).
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_decision' --output-on-failure              # rc=0
1/1 Test #140: test_iems_pf_decision ............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

Printed intermediates from `green-run.log` (`%.17g`):

```
A1 P=100 Q=0 pf_target=0.95 -> valid=1 sigma=+1 qt=32.868410517886318 tol=0.29999999999999999 band=[-32.868410517886318,32.868410517886318] ref=0 target=0 need=0
A2 P=100 Q=40 pf_target=0.95 -> valid=1 sigma=+1 qt=32.868410517886318 tol=0.29999999999999999 band=[-32.868410517886318,32.868410517886318] ref=32.568410517886321 target=32.568410517886321 need=7.4315894821136794
A3 P=100 Q=-40 pf_target=-0.95 -> valid=1 sigma=-1 qt=32.868410517886318 tol=0.29999999999999999 band=[-32.868410517886318,32.868410517886318] ref=32.568410517886321 target=-32.568410517886321 need=-7.4315894821136794
A4 P=2 Q=40 pf_target=0.95 -> valid=1 sigma=+1 qt=0.65736821035772641 tol=0.29999999999999999 band=[-0.65736821035772641,0.65736821035772641] ref=0.35736821035772642 target=0.35736821035772642 need=39.642631789642273
A5 P=100 Q=40 pf_target=1 -> valid=1 sigma=+1 qt=0 tol=0 band=[-0,0] ref=0 target=0 need=40
A6-pf-target-nan P=100 Q=40 pf_target=nan -> valid=1 sigma=+1 qt=25.062362435346852 tol=0.29999999999999999 band=[-25.062362435346852,25.062362435346852] ref=24.762362435346851 target=24.762362435346851 need=15.237637564653149
A6-resolver-0.5 P=100 Q=40 pf_target=0.5 -> valid=1 sigma=+1 qt=25.062362435346852 tol=0.29999999999999999 ref=24.762362435346851 target=24.762362435346851 need=15.237637564653149
A7 parity: 162 vectors (44 in band), decision matches helper
A8 property: 10000 targets, 0 invalid, 8639 resolver fallbacks, 0 violations
property: 10000 ticks, 4838 transitions, 2468 waiting-start ticks, states seen disabled=1 standby=1 running=1 fault=1, 0 violations
```

Case counts: 15 test functions. The 11 existing functions are unchanged and
all pass. The four new functions cover A1-A5 golden vectors, 9 A6 invalid or
resolver cases, 162 A7 parity vectors, and 10000 A8 random targets with 0
counterexamples. `q_band_lo` at qt=0 prints `-0`, which equals 0.0 and keeps
the `q_band_lo == -qt` invariant exactly.

## Decision tests unchanged, and decision parity

`git diff 8d48e170 -- tests/test_iems_pf_decision.c` removes only the six
`cmocka_unit_test` registry lines in `main()`; the replacement registry is a
superset with the same 11 entries plus the four new ones. No assertion,
constant or expected value changed (log `decision-tests-unchanged.log`):

```
== test file removed lines vs base (8d48e170) ==
-        cmocka_unit_test(test_formula_golden),       cmocka_unit_test(test_low_power),
-        cmocka_unit_test(test_start_delay_sequence), cmocka_unit_test(test_start_delay_boundaries),
-        cmocka_unit_test(test_enable_gate),          cmocka_unit_test(test_fault_and_recovery),
-        cmocka_unit_test(test_config_fallbacks),     cmocka_unit_test(test_bad_config),
-        cmocka_unit_test(test_q_tol_small_p),        cmocka_unit_test(test_closed_interval_boundaries),
```

Stronger evidence: a temporary differential harness linked the base
`iems_pf_decision.c` (symbols renamed with `-D`) against the green one and
compared every public output field bit-for-bit on the same cfg/state/input,
including NULL state and invalid carried states. 100000 random cases, 0
mismatches (`differential/diff_harness.c`, `differential/differential.log`):

```
differential: 100000 cases, 0 mismatches
```

This is exact `memcmp` on q_target and q_last, plus state, reason, timer and
last_ts equality. The cmocka `assert_float_equal` macro in the repo suite casts
its arguments to float, so the printed `%.17g` values and the differential
harness carry the double-precision evidence; the suite follows the existing
test convention.

## Mutations (A9)

Each mutation is applied to the green helper, rebuilt, and run; the intended
tests must fail. `git checkout --` restores the file, rebuild and run must
return 15/15 rc=0. Runner `/tmp/p5-03c-pf-target-verify/run_mutations.py`,
logs `mutation-<name>.log`, `mutation-<name>-restored.log`, summary
`mutation-results.txt`.

| # | mutation | red failing tests | red rc | restore |
| --- | --- | --- | --- | --- |
| a | tol cap `0.30` -> `0.5` | golden, low_power, start_delay_sequence, config_fallbacks, closed_interval_boundaries, property_10k, target_formula_golden, target_invalid | run 8 | 15/15 rc=0 |
| b | clip inner edge `qt-tol` -> `qt` | golden, low_power, start_delay_sequence, config_fallbacks, q_tol_small_p, closed_interval_boundaries, property_10k, target_formula_golden, target_invalid, target_property_10k | run 10 | 15/15 rc=0 |
| c | sigma always `+1` | target_formula_golden, target_invalid | run 2 | 15/15 rc=0 |
| d | q_need -> `target-q` | target_formula_golden, target_invalid, target_property_10k | run 3 | 15/15 rc=0 |

Mutations a and b also turn existing decision tests red, which is expected now
that the decision consumes the helper. Mutation c fails only the new sigma
assertions: q_target itself is `clip(q_pcc, +/-edge)` in either sign because
sigma cancels in `q_ref*sigma`, so the helper's sigma field and q_need sign are
what A3 pins. All four restored builds end `[  PASSED  ] 15 test(s).`

## Guards (A10)

Run in the worktree on the final tree, logs `guard-*.log`:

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

## Deviations and residuals

1. Ticket A4 parenthetical. `0.5*qt < 0.3` is false (`0.328684 > 0.30`); the
   0.30 cap wins. Expected tol=0.30 and edge=0.357 are correct as stated.

2. Ticket rule 2 was corrected during the run to the resolver's real band
   [0.8, 1.0] with sign kept. No code or expectation change was needed: the
   helper always called the existing resolver, and `A6-resolver-0.5` pins
   `0.5 -> +0.97`.

3. Diff size. 360 insertions and 24 deletions across the three allowed files
   (`iems_pf_decision.h` 45, `iems_pf_decision.c` 43, test file 296). The
   ticket expected <300 lines; the excess is the A1-A8 per-vector logging,
   the 162-vector parity test and the 10k property test. The code diff stays
   under the about 500 line `/interrogate` threshold; no module outside the
   ticket scope is touched.

4. Decision behavior equivalence. The inline version used
   `fmin(|pf_target|, 1.0)` and `fabs(q_al) <= qt`; the helper uses
   `clip(|pf_target|, 0.01, 1.0)` and the two-sided band check. After
   `resolve_pf_target` the magnitude is in [0.8, 1.0], so the lower clip never
   binds; for finite q_al and qt>=0 the two in-band forms are the same
   predicate. The 100k differential run confirms bit-identical outputs.

5. Root evidence file. The base tree tracks `verify.md` from the EV-active
   slice; this branch replaces it with the PF-target evidence, following the
   sibling slice convention. The EV-active evidence remains on its own branch.

6. Not run, per the ticket and the parent brief: full ctest, other-arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, v3 trace parity, and anything under
   `/home/edge/EdgeC` beyond the `git worktree add`. No push, no merge.

## Files

- `/tmp/iems-p5-03c-pf-target/wt/cmd/iems/iems_pf_decision.h` (contract and doc)
- `/tmp/iems-p5-03c-pf-target/wt/cmd/iems/iems_pf_decision.c` (helper + decision call)
- `/tmp/iems-p5-03c-pf-target/wt/tests/test_iems_pf_decision.c` (A1-A8 tests, old ones untouched)
- `/tmp/p5-03c-pf-target-verify/` (configure, red, green, final, mutation, guard, independent-value and differential logs)
