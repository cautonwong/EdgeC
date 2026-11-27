# P5-03c-pf-alloc verify: pure per-PCS PF reactive allocation

Unit goal: add the pure module `iems_pf_alloc` that turns station `q_total` and
`q_avail` plus per-PCS `{weight, p_max, p_cur, eligible, failed}` into per-PCS
percentages, equivalent reactive power, `max_abs_pct`, dispatch counts and the
failed mask. It performs no IO, no PID and no decision-state change; the caller
dispatches the percentages and backfills `failed`.

Blast radius: `cmd/iems/iems_pf_alloc.{h,c}`, `tests/test_iems_pf_alloc.c` and
the two CMake registrations. `iems_pf_gain.{h,c}` and
`iems_pf_decision.{h,c}` are untouched.

Base: `worktree-P5-03c-pf-gain` `1c328628`. Branch `worktree-P5-03c-pf-alloc`.

## Commits

- Red: `d24764c095492343a062f37b02886742acd9661d` (interface header, tests,
  BAD_CONFIG stub, CMake registration; all 12 cases fail against the stub).
- Green: `dfaf123a96d00a8aeb1f604b4717c7b6aca29f09` (implementation; 12/12).

## Rules implemented

```
c   = p_max > |p_cur| ? sqrt(p_max^2 - p_cur^2) : 0
w   = weight <= 0 ? 1 : weight
w_c = w * c
participates = eligible && w_c >= 0.01 (and w_c finite)
q   = q_avail > 0.1 ? clamp(q_total, -q_avail, q_avail) : q_total
q_i = q * w_c / weight_sum        first round
q_i = q * w_c / weight_ok         when failed > 0, ok > 0, weight_ok > 0.01
pct = c > 0.1 ? q_i / c * 100 : 0
quantize: clamp [-100,100]; 0 < |pct| < 0.1 -> +/-0.1; round(pct*10)/10 (C round)
```

## Expected values derived from the spec, not the implementation

Hand derivations:

| case | derivation | expected |
| --- | --- | --- |
| A1 | w_c=10+10, weight_sum=20, q=10; q_i=10*10/20=5; pct=5/10*100 | pct 50/50, actual 5+5=10, max 50, ok 2 |
| A2 | w_c=1*10=10 and 2*10=20, weight_sum=30, q=15; q_i=150/30=5 and 300/30=10; pct 50 and 100 | pct 50/100, actual 5+10=15, max 100 |
| A6 | w_c=10+10+10, weight_sum=30, q=30, #1 failed; weight_ok=20; q_i=30*10/20=15; pct=150 -> clamp 100 | pct 100/0/100, actual 10+0+10=20, failed 1, ok 2 |
| A6b | same, q=10; q_i=10*10/20=5; pct=5/10*100 | pct 50/0/50, actual 5+0+5=10 |
| A3 | weight_sum=20, q=30; q_i=15; pct=150 -> clamp | pct 100/100, actual 10+10=20 |
| A4min | q=0.001, c=10; raw pct=0.001/10*100=0.01; minimum step | pct 0.1, actual 0.1/100*10=0.01 |
| A8 | q=100, q_avail=20; q=20; q_i=10; pct 100 | available 20, clipped, actual 20 |

A5 IEEE double path, C evaluation order `q_i = q*w_c/weight_sum`,
`pct = q_i/c*100`:

```
q=3.334: q_i=3.3340000000000005 pct=33.34 pct*10=333.40000000000003 -> 33.3
q=3.335: q_i=3.335              pct=33.35 pct*10=333.5              -> 33.4
q=0.025: q_i=0.025              pct=0.25  pct*10=2.5                -> 0.3
```

The third vector separates C round (half away from zero) from half-even
rounding, which would produce 0.2. The A5 33.35 vector does not separate them
because half-even also rounds 333.5 up to the even 334.

Independent Python evaluation of the spec formulas (not the implementation),
`python3 -I /tmp/p5-03c-pf-alloc-verify/derive_expected.py`:

```
A1 q=10: status=OK pct=[50.0, 50.0] actual=[5.0, 5.0]
    sum=10.0 max_abs=50.0 ok=2 failed=0 available=10.0 clipped=False
A1 q=-10: status=OK pct=[-50.0, -50.0] actual=[-5.0, -5.0]
    sum=-10.0 max_abs=50.0 ok=2 failed=0 available=-10.0 clipped=False
A2 q=15: status=OK pct=[50.0, 100.0] actual=[5.0, 10.0]
    sum=15.0 max_abs=100.0 ok=2 failed=0 available=15.0 clipped=False
A3 q=30: status=OK pct=[100.0, 100.0] actual=[10.0, 10.0]
    sum=20.0 max_abs=100.0 ok=2 failed=0 available=30.0 clipped=False
A4 q=0.01: status=OK pct=[0.1] actual=[0.01]
A4min q=0.001: status=OK pct=[0.1] actual=[0.01]
A6 q=30: status=OK pct=[100.0, 0.0, 100.0] actual=[10.0, 0.0, 10.0]
    sum=20.0 max_abs=100.0 ok=2 failed=1 available=30.0 clipped=False
A6b q=10: status=OK pct=[50.0, 0.0, 50.0] actual=[5.0, 0.0, 5.0]
    sum=10.0 max_abs=50.0 ok=2 failed=1 available=10.0 clipped=False
A8 q=100 q_avail=20: status=OK pct=[100.0, 100.0] actual=[10.0, 10.0]
    sum=20.0 max_abs=100.0 ok=2 failed=0 available=20.0 clipped=True
```

For the verifier: A6b is the easiest independent derivation. Three equal
`c=10` units, q=10, unit index 1 failed. weight_ok = 10+10 = 20;
q_i = 10*10/20 = 5; pct = 5/10*100 = 50; actual = 50/100*10 = 5 per successful
unit. Expected `pct [50, 0, 50]`, `actual_q 10`, `max_abs_pct 50`,
`dispatch_ok 2`, `dispatch_failed 1`.

## Build and focused tests

Configure (ticket command), rc=0:

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
-- Build files have been written to: /tmp/iems-p5-03c-pf-alloc/wt/build
```

Build with `-j2` because four cores are shared by three agents, rc=0.

Red run (stub module, commit `d24764c0`):

```
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_alloc
exit=12
[==========] tests: 12 test(s) run.
[  PASSED  ] 0 test(s).
[  FAILED  ] test_equal_weights
[  FAILED  ] test_weighted_share
[  FAILED  ] test_capacity_clamp
[  FAILED  ] test_min_step
[  FAILED  ] test_quantize
[  FAILED  ] test_redistribution
[  FAILED  ] test_failed_only_counted_when_participating
[  FAILED  ] test_all_failed_is_ok_with_no_dispatch
[  FAILED  ] test_no_capacity
[  FAILED  ] test_q_avail_clip
[  FAILED  ] test_bad_input
[  FAILED  ] test_property_10k
```

ctest red form, rc=8: `test_iems_pf_gain` passed, `test_iems_pf_alloc` failed.
Logs: `/tmp/p5-03c-pf-alloc-verify/red-build.log`,
`red-test.log`, `red-ctest.log`.

Green run (commit `dfaf123a`):

```
$ cmake --build build --target test_iems_pf_alloc test_iems_pf_gain -j2   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_alloc|test_iems_pf_gain' --output-on-failure          # rc=0
1/2 Test #139: test_iems_pf_gain ................   Passed    0.00 sec
2/2 Test #140: test_iems_pf_alloc ...............   Passed    0.01 sec
100% tests passed, 0 tests failed out of 2
```

`test_iems_pf_alloc` reports 12/12 cases. Property line:

```
[A9] property 10k: ok=9495 no_capacity=505 redistributed=3962 clipped=3880
     failed_units=4377 no_dispatch=415 counterexamples=0
```

0 counterexamples for: the independent spec reference (pct, actual_q, result
sum/max/counts/available/clipped), pct bounds and one-decimal form, failed pct
0, and bit-identical repeat calls (determinism). Logs:
`/tmp/p5-03c-pf-alloc-verify/green-build.log`, `green-ctest.log`,
`green-test-output.log`, `final-ctest.log`.

## Mutations (A10)

Each mutation is applied to the green implementation, the focused target is
rebuilt and run, then `git checkout -- cmd/iems/iems_pf_alloc.c` restores and
the green run repeats. All four restores ended `test_rc=0`,
`[  PASSED  ] 12 test(s).`.

| # | mutation | red result | log |
| --- | --- | --- | --- |
| a | remove the `[-100,100]` clamp | `test_capacity_clamp` (150 != 100), `test_redistribution`, `test_q_avail_clip`, `test_property_10k` (9035 counterexamples); exit=4 | `mutation-a-no-clamp.log`, restore `mutation-a-no-clamp-restored.log` |
| b | remove the 0.1 minimum step | `test_min_step` (A4min pct 0, expected 0.1); exit=1 | `mutation-b-no-minstep.log`, restore `mutation-b-no-minstep-restored.log` |
| c | redistribution uses `weight_sum` instead of `weight_ok` | `test_redistribution` (A6b 33.3 != 50), `test_property_10k`; exit=2 | `mutation-c-weight-sum.log`, restore `mutation-c-weight-sum-restored.log` |
| d | remove `round(pct*10)/10` | `test_quantize` (33.34 != 33.3), `test_property_10k` (27874 counterexamples); exit=2 | `mutation-d-no-round.log`, restore `mutation-d-no-round-restored.log` |

Mutation driver: `/tmp/p5-03c-pf-alloc-verify/run_mutations.sh`, summary
`mutation-summary.log`.

Two ticket vectors cannot catch their mutation on their own, so the suite adds
distinguishing vectors (see Deviations 1 and 2): A6b for mutation c and A4min /
A4neg for mutation b. Mutation b is invisible to the A9 property because
rounding without the step still leaves every pct at 0 or 0.1.

## Guards (A11)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .   # rc=0
$ python3 ci/scripts/check_stack_usage.py --root .         # rc=0
$ python3 ci/scripts/check_alloc_null.py --root .          # rc=0
$ python3 ci/scripts/check_component_boundary.py --root .  # rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .     # rc=0
```

Last lines: `[ZERO_DYNAMIC_MEMORY_GUARD] No new violations.`,
`[STACK_USAGE_GUARD] No new violations.`, `[ALLOC_NULL_GUARD] No violations.`,
`[COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none`,
`[PLANE_ISOLATION_GUARD] No new violations.` Logs:
`/tmp/p5-03c-pf-alloc-verify/guard-*.log`.

## Deviations and residuals

1. **Ticket A6 does not distinguish `weight_ok` from `weight_sum`.** With three
   equal `c=10` units and q=30, both denominators drive every successful unit
   past the 100% clamp (150/20 and 150/30 both clamp to 100), so mutation c
   would stay green on A6 alone. A6b uses q=10 where the two give 50% vs 33.3%.
   The A6 golden is kept exactly as the ticket states.

2. **Ticket A4 does not exercise the 0.1 minimum step.** q=0.01 and c=10 give
   raw pct 0.1, which round and min-step both leave at 0.1, so removing the
   step would keep A4 green. A4min (q=0.001, raw pct 0.01) and A4neg pin the
   rule; without it they output 0. The A4 golden is kept exactly as stated.

3. **NO_CAPACITY zeroes `available_q` and `clipped` too.** The ticket says
   "全 0 输出" for NO_CAPACITY and the result fields are part of the output, so
   a clipped q_total reports 0 rather than the clipped value. A7a pins this.

4. **All participating units failed, but capacity exists, returns OK with
   `dispatch_ok` 0.** The ticket defines NO_CAPACITY only by
   `weight_sum < 0.01`, and the status enum has no dispatch-failure value; v3
   returned -1 here. The caller reads `dispatch_ok`/`dispatch_failed`. Pinned
   by A6d and documented in the header. If the operator prefers the v3
   failure semantic, the options are to reuse NO_CAPACITY (loses the
   "capacity existed" meaning) or add a fourth status (changes the ticket's
   data shape). This unit keeps OK.

5. **Per-unit non-finite fields are local, scalars are global.** Ticket rule 8
   lists p_max/p_cur/weight in the BAD_CONFIG parenthesis and then says a
   single unit's non-finite value makes that unit unusable "不整体失败". The
   second clause is the only consistent reading and is implemented: only
   q_total/q_avail non-finite return BAD_CONFIG. A8unit/A8unit2/A8unit3 pin it.

6. **BAD_CONFIG zeroes at most `IEMS_PF_ALLOC_MAX_UNITS` out entries.** For
   count > 64 the module refuses to trust the caller's array length past its
   fixed capacity and zeroes the first 64. Documented in the header; the
   count=65 test checks `out[0]` and the status.

7. **Diff size is 1015 inserted lines** across five files (`iems_pf_alloc.h`
   119, `iems_pf_alloc.c` 145, `test_iems_pf_alloc.c` 746, two CMake lines).
   This exceeds the ticket's ~500-line `/interrogate` threshold, almost all of
   it the required A1-A9 cases with per-case input/output logging plus the
   10k property test. The threshold applies before entering `feat/iems`; this
   unit is not merged.

8. Not run, per the ticket and parent brief: full ctest, arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push, no
   merge, no docs changes.

## Files

- `/tmp/iems-p5-03c-pf-alloc/wt/cmd/iems/iems_pf_alloc.h` (new interface)
- `/tmp/iems-p5-03c-pf-alloc/wt/cmd/iems/iems_pf_alloc.c` (new implementation)
- `/tmp/iems-p5-03c-pf-alloc/wt/tests/test_iems_pf_alloc.c` (new tests)
- `/tmp/iems-p5-03c-pf-alloc/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-pf-alloc/wt/tests/CMakeLists.txt` (add test target)
- Evidence logs: `/tmp/p5-03c-pf-alloc-verify/`

## Fix round after dev verification (2026-11-27)

A plan with capacity but every participating unit failed used to return `OK` with `dispatch_ok 0`, which a caller could mistake for a successful zero plan. It now returns the distinct `IEMS_PF_ALLOC_NO_DISPATCH`; `NO_CAPACITY` stays reserved for `weight_sum < 0.01`, so the caller can tell the two apart without reading counters.

- Red: `test_all_failed_is_no_dispatch` and the property oracle failed with `OK != NO_DISPATCH` (`fix-red-ctest.log`).
- Green: focused 2/2 after the typed status (`fix-green-ctest2.log`).
- Mutation: disable the `dispatch_ok == 0` return -> A6d and property red; restore -> green (`mutation-no-dispatch*.log`).
- Expected from the spec: capacity exists but no successful unit -> NO_DISPATCH, dispatch_ok 0, dispatch_failed N, pct/actual 0, available_q still the clipped request.

## Post-interrogation fix (2026-11-27)

The PF stack adversary found that `result==NULL` returned BAD_CONFIG before touching `out`, while the header claimed bad input zeroes outputs. The intended contract is now explicit and pinned: `result==NULL` returns BAD_CONFIG without touching `out` (the caller violated a precondition); the header says so, and a sentinel test asserts the bytes are unchanged. Mutation (zero the sentinel on that path) fails `test_bad_input`; restored green (`/tmp/p5-03c-pf-alloc-verify/mutation-result-null*.log`).
