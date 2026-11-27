# P5-03c-pf-dispatch verify: pure PF allocation -> model-command composition

Unit goal: add the thin pure `iems_pf_dispatch_plan` that runs
`iems_pf_alloc_plan` and folds its result into the values v3
`pf_reactive_allocate` derives at the end (strategy_pf_ctrl.c:414-445):
`q_cmd_model = alloc.actual_q`,
`q_last_cmd = q_cmd_model * iems_pf_gain_effective(gain)`,
`max_abs_pct = alloc.max_abs_pct`, with the typed alloc status propagated.
No gain state update, no safety loop, no IO.

Blast radius: `cmd/iems/iems_pf_dispatch.{h,c}`, `tests/test_iems_pf_dispatch.c`
and the two CMake registrations. `iems_pf_alloc.{h,c}`, `iems_pf_gain.{h,c}`
and `iems_pf_safety.{h,c}` are untouched.

Base: `interrogate-P5-03c-pf-stack` `0be2d73b`. Branch
`worktree-P5-03c-pf-dispatch`. Worktree `/tmp/iems-p5-03c-pf-dispatch/wt`.

## Commits

- Red: `0e454361be0657cb71796c0a5b6cd176a59d2414` (interface header, stub
  module, full behavior tests, both CMake registrations).
- Green: `e8a4c6d7df16ec4a6167fae9b9c029dc29e7327f` (implementation only).

## Formulas and hand derivations

From the ticket five-column spec:

```
c           = p_max > |p_cur| ? sqrt(p_max^2 - p_cur^2) : 0
w_c         = (weight <= 0 ? 1 : weight) * c
q_i         = q_total * w_c / weight_sum
pct         = quantize(q_i / c * 100)
actual_q    = sum of pct/100 * c over successful units
effective   = gain_ever_id ? max(plant_gain_id, 0.50) : 2.00
q_cmd_model = alloc.actual_q
q_last_cmd  = q_cmd_model * effective
```

A1 (gain unidentified, effective 2.0): two units weight 1, p_max 10,
p_cur 0 -> c = 10, w_c = 10, weight_sum = 20. q = 10 gives
q_i = 10 * 10 / 20 = 5, pct = 5 / 10 * 100 = 50, actual = 5 each,
alloc.actual_q = 10. `q_cmd_model = 10`, `q_last_cmd = 10 * 2.0 = 20`,
`max_abs_pct = 50`.

A2 (identified 0.98): the same allocation gives q_cmd_model = 10;
`q_last_cmd = 10 * 0.98 = 9.8`. In IEEE double `0.98 * 10` is
`9.799999999999999822...` and the literal `9.8` is
`9.800000000000000710...`; the 8.9e-16 difference is below the test's 1e-12
tolerance.

A3 (q_avail 4): `q_avail > 0.1` clamps q_total to 4 and sets clipped.
q_i = 4 * 10 / 20 = 2, pct = 2 / 10 * 100 = 20, actual = 2 each, so
alloc.actual_q = 4 and `q_cmd_model = 4`, `q_last_cmd = 4 * 2.0 = 8`,
`max_abs_pct = 20`.

A4 (three failed units): weight_sum = 30 but dispatch_ok = 0, so alloc
returns NO_DISPATCH with actual 0 and max 0. q_cmd_model = 0 ->
q_last_cmd = 0, dispatch_failed = 3.

A5 (p_max 0): c = 0 because `0 > 0` is false, w_c = 0, weight_sum = 0 <
0.01 -> NO_CAPACITY with every numeric field 0.

A6 (units NULL / out NULL / count 0): BAD_CONFIG (status 3) with every
numeric field 0, no crash.

A7 (gain NULL): `iems_pf_gain_effective(NULL) = 2.00`, so the A1 inputs give
`q_last_cmd = 20`.

A verifier can independently derive A3 end to end: clamp 10 to ±4 -> 4;
4 * 10 / 20 = 2 per unit; 2 / 10 * 100 = 20%; 20% of c=10 is 2 kvar each,
4 total; 4 * 2.0 = 8.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON                 # rc=0
```

The ticket's build line uses `-j"$(nproc)"`; this run used `-j2` because the
four cores are shared by three agents.

Red run (`0e454361`, stub module, before the implementation):

```
$ cmake --build build --target test_iems_pf_dispatch -j2  # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_dispatch
                                                          # exit=8
[ RUN      ] test_unidentified_gain     [ FAILED ]
[ RUN      ] test_identified_gain       [ FAILED ]
[ RUN      ] test_q_avail_clip          [ FAILED ]
[ RUN      ] test_all_failed_no_dispatch[ FAILED ]
[ RUN      ] test_no_capacity           [ FAILED ]
[ RUN      ] test_bad_input             [ FAILED ]
[ RUN      ] test_null_gain             [ FAILED ]
[ RUN      ] test_property_10k          [ FAILED ]
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 8 test(s), listed below: (all eight names above)
```

The A1 failure line was `fabs(out[0].pct - 50.0) <= 1e-12 is not true`; the
A4 line was `0 != 2` (stub OK vs NO_DISPATCH). ctest form, rc=8:
`142 - test_iems_pf_dispatch (Failed)`.

Green run (`e8a4c6d7`, ticket acceptance command):

```
$ cmake --build build --target test_iems_pf_dispatch test_iems_pf_alloc \
    test_iems_pf_gain -j2                                 # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_dispatch|test_iems_pf_alloc|test_iems_pf_gain' --output-on-failure
                                                          # rc=0
1/3 Test #139: test_iems_pf_gain ................   Passed
2/3 Test #140: test_iems_pf_alloc ...............   Passed
3/3 Test #142: test_iems_pf_dispatch ............   Passed
100% tests passed, 0 tests failed out of 3
```

`test_iems_pf_dispatch` binary: `[ PASSED ] 8 test(s).`, rc=0. Key lines:

```
[A1] alloc_status=0 actual(q_cmd)=10 g_use=2 q_last=20 max_abs=50 ok=2 failed=0 clipped=0
[A2] alloc_status=0 actual(q_cmd)=10 g_use=0.97999999999999998 q_last=9.8000000000000007 max_abs=50 ok=2 failed=0 clipped=0
[A3] alloc_status=0 actual(q_cmd)=4 g_use=2 q_last=8 max_abs=20 ok=2 failed=0 clipped=1
[A4] alloc_status=2 actual(q_cmd)=0 g_use=2 q_last=0 max_abs=0 ok=0 failed=3 clipped=0
[A5] alloc_status=1 actual(q_cmd)=0 g_use=2 q_last=0 max_abs=0 ok=0 failed=0 clipped=0
[A6a] units NULL -> status=3 q_cmd=0 q_last=0
[A6b] out NULL   -> status=3 q_cmd=0 q_last=0
[A6c] count 0    -> status=3 q_cmd=0 q_last=0
[A7] alloc_status=0 actual(q_cmd)=10 g_use=2 q_last=20 max_abs=50 ok=2 failed=0 clipped=0
[A8] property 10k: ok=7217 no_capacity=1708 no_dispatch=956 bad_config=119
     clipped=4058 failed_units=3731 zero_cmd=2783 negative_q=3575 null_gain=2527
     counterexamples=0 | expect 0 counterexamples, every class > 0
```

The property loop calls `iems_pf_alloc_plan` with the same inputs as the
reference, then checks: status equality, per-unit `pct`/`actual_q` equality,
`q_cmd_model == alloc.actual_q`, `max_abs_pct == alloc.max_abs_pct`, copied
counts/`clipped` on OK/NO_DISPATCH, every numeric field 0 otherwise,
`q_last_cmd == q_cmd_model * effective(gain)`, zero command -> zero q_last,
and a second call every 1000 ticks for determinism. It reports 0
counterexamples and exercises every status class.

Logs: `/tmp/p5-03c-pf-dispatch-verify/red-configure.log`, `red-build.log`,
`red-test.log`, `red-ctest.log`, `green-build.log`, `green-test-output.log`,
`green-ctest.log`.

## Mutations (A9)

Each mutation is applied to the green implementation, the focused test is
rebuilt and run, then the file is restored with `git checkout --` and the
green run repeats. Every restore ended `[ PASSED ] 8 test(s).` with
`restore test rc=0`.

| # | mutation | red result | log |
| --- | --- | --- | --- |
| a | raw `plant_gain_id` instead of `effective` (`gain ? gain->plant_gain_id : IEMS_PF_GAIN_INIT`) | `test_unidentified_gain`, `test_q_avail_clip`, `test_null_gain`, `test_property_10k`; rc=4 | `mutation-a-raw-gain.log` |
| b | `q_last_cmd = q_target_kvar` instead of `q_cmd_model * effective` | `test_unidentified_gain`, `test_identified_gain`, `test_q_avail_clip`, `test_null_gain`, `test_property_10k`; rc=5 | `mutation-b-q-target.log` |
| c | NO_DISPATCH carries `q_target_kvar` as q_cmd (A4 line: q_cmd=10 q_last=20) | `test_all_failed_no_dispatch`, `test_property_10k`; rc=2 | `mutation-c-no-dispatch.log` |
| d | pass `0.0` as q_avail to alloc (A3 line: pct 50/50, actual 10, clipped 0) | `test_q_avail_clip`, `test_property_10k`; rc=2 | `mutation-d-q-avail.log` |

Restores: `mutation-<name>-restored.log` for each of the four. All logs under
`/tmp/p5-03c-pf-dispatch-verify/`.

## Guards (A10)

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
pinned.` (the raw logs prefix each with a check mark). Logs:
`/tmp/p5-03c-pf-dispatch-verify/guard-*.log`.

## Deviations and residuals

1. **The ticket contradicts itself on the signature.** Rule 1
   (`iems_pf_dispatch_plan(..., iems_pf_alloc_out_t *out,
   iems_pf_dispatch_result_t *result)`), rule 3 and A6 name a `result`
   out-parameter and its NULL case. The 数据形状 prototype instead returns
   `iems_pf_dispatch_result_t` by value, and both 数据形状 and 设计优先 say to
   return the struct rather than a status code. This unit follows the
   数据形状 prototype and the stack convention (`iems_pf_evaluate`,
   `iems_pf_safety_step` are return-by-value), and covers `units` NULL,
   `out` NULL and count 0 (A6a-c). A6's "result NULL" case is unreachable
   under this signature. Alternatives if the out-parameter was intended:
   (B) add `iems_pf_dispatch_result_t *result` and return the same struct,
   or (C) alloc-style status return plus a result out-parameter. Operator
   decision needed before this branch lands; the tests and header would need
   the A6 row updated.

2. **Diff size is 463 inserted lines** across five files
   (`iems_pf_dispatch.h` 66, `iems_pf_dispatch.c` 31,
   `test_iems_pf_dispatch.c` 361, four CMake lines). The ticket expects
   < 300. The excess is the per-case logs and the 10k property test the
   ticket requires. `/interrogate` was not run in this unit: the diff is
   under the AGENTS.md ~500-line threshold, the parent brief limits this unit
   to focused tests and guards, and the branch is stacked, not merged.

3. **Mutation (c) had to change shape to go red.** Copying
   `alloc.actual_q` on NO_DISPATCH cannot fail A4 because alloc already
   reports actual 0 there. The applied mutation treats NO_DISPATCH as
   dispatchable and carries `q_target_kvar` as the command
   (q_cmd=10, q_last=20), which is the failure the ticket's "(c) NO_DISPATCH
   仍取 actual/q_last" is aimed at.

4. **`clipped` is false on NO_CAPACITY and BAD_CONFIG.** `iems_pf_alloc_plan`
   zeroes its result on those paths, and this module copies `clipped` only on
   OK/NO_DISPATCH. The ticket does not list `clipped` for failure paths; the
   behavior matches alloc.

5. **count > IEMS_PF_ALLOC_MAX_UNITS is alloc's BAD_CONFIG**, propagated
   without a separate check here. Rule 3 lists only NULL and count 0, and
   rule 4 says alloc validates its inputs; A6 does not cover the上限.

6. Not run, per the ticket and the parent brief: full ctest, arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push,
   no merge. The module is not wired to the coordinator or app, and the
   safety loop / gain update / P0-04a frame parity remain later slices.

7. This file replaces the stack-root `verify.md` (the stack convention: one
   evidence file at the root, each slice overwriting it). The earlier PF
   slices' evidence remains in their commits, e.g. `a5d4f49c`.

## Files

- `/tmp/iems-p5-03c-pf-dispatch/wt/cmd/iems/iems_pf_dispatch.h` (new interface)
- `/tmp/iems-p5-03c-pf-dispatch/wt/cmd/iems/iems_pf_dispatch.c` (new implementation)
- `/tmp/iems-p5-03c-pf-dispatch/wt/tests/test_iems_pf_dispatch.c` (new tests)
- `/tmp/iems-p5-03c-pf-dispatch/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-pf-dispatch/wt/tests/CMakeLists.txt` (add test target)

## Fix round 2026-11-28: q_last gain is the v3 dispatch clamp, not effective

The PF composition audit found that `q_last_cmd` used
`iems_pf_gain_effective(gain)`, which is 2.0 before the first identification.
v3 computes `g_use = max(plant_gain_id, 0.5)` at `strategy_pf_ctrl.c:433-437`
with `plant_gain_id` initialized to 1.0 (`:948`), so the pre-ID scale is 1.0,
not 2.0. q_last feeds `q_load = q_pcc + q_last` and the landing prediction, so
the old value changed control behavior, not only telemetry. The ticket itself
carried the wrong formula.

Fix: `dispatch_scale(gain) = max(plant_gain_id, 0.5)`, NULL reads as 1.0,
non-finite as 0.5. Goldens: A1 10 (was 20), A3 4 (was 8), A7 10 (was 20); A2
9.8 unchanged.

Red first (corrected tests, old module):

```
[A1] actual(q_cmd)=10 g_use=1 q_last=20 | expect q_last 10
[  FAILED  ] test_unidentified_gain
[A3] actual(q_cmd)=4 g_use=1 q_last=8 | expect q_last 4
[  FAILED  ] test_q_avail_clip
```

Green after the fix:

```
[A1] g_use=1 q_last=10
[A2] g_use=0.98 q_last=9.8
[A3] g_use=1 q_last=4
[A7] NULL gain -> g_use=1 q_last=10
[A8] property 10k: counterexamples=0
[  PASSED  ] 8 test(s).
```

Mutations (red, restored green):

```
old_effective  FAILED test_unidentified_gain   (use iems_pf_gain_effective)
fixed_one      FAILED test_identified_gain      (return 1.0 always)
null_min       FAILED test_null_gain            (NULL reads 0.5)
```

Five guards on the fixed tree: all rc=0. Logs under
`/tmp/p5-03c-pf-dispatch-verify/fix-*.log` and `mutation-*.log`.
