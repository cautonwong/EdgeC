# P5-03c-pf-safety verify: pure PF safety helpers

Unit goal: add the pure module `iems_pf_safety` with the v3 PF safety rules:
over-compensation (strict `|pf| > |target| + deadband`), the no-response
counter (`dm > 0.50`, `dq < 0.15*dm`, fault at 5, reset rules), pair refresh,
the apply factor (0.75 soft backoff, 0.5 ramp-down, `|r| < 0.50` -> 0) and the
dispatch hold timing (`now == timer` active, `now - timer == hold` inactive).
No state machine, IO, clock, PID or allocation changes.

Blast radius: `cmd/iems/iems_pf_safety.{h,c}`, `tests/test_iems_pf_safety.c`,
and the two CMake registrations. `iems_pf_decision.{h,c}` and
`iems_pf_gain.{h,c}` are untouched (the diff below lists five files).

Base: `worktree-P5-03c-pf-gain` `1c328628`. Branch `worktree-P5-03c-pf-safety`.

## Commits

- Red: `a7ebdd50f80a0af0e0b32adac4b119a02bf7221b` (final interface header,
  stub module, full behavior tests, CMake registration).
- Green: `d17c852e784acfd84849cd87f50618cc40243061` (implementation only).

The red commit was amended once before the implementation was committed: the
first property generator drew every sample from the LCG's low bits, which
repeat with a short period under an 8-draw stride, so every tick read
`mags[2]` and the no-response class was never exercised. The fix draws from
the high bits (`lcg_next >> 16`). Red was re-run against the stub with the
fixed test before the green commit; the SHA above and the red output below
belong to the fixed test.

## Expected values derived from the spec, not the implementation

Formulas from the ticket five-column spec
(`/home/edge/migration/p5-03c-pf-safety-2026-11-27.md`) and iems_v3
`strategy_pf_ctrl.c:218-222,448-462,749-752,774-817`:

```
over  = |pf| > |pf_target| + pf_deadband                (strict >)
dm    = |q_cmd_model - q_cmd_model_prev|
dq    = |q_pcc - q_pcc_prev|
noresp: dm > 0.50 && dq < 0.50 * dm * 0.30 -> count++
        count >= 5                         -> count = 0, fault = true
        else id_updated || dm <= 0.50      -> count = 0
        else                               -> count unchanged
pair  = id_updated || |dm| <= 0.50
apply = q * factor; non-finite or |q * factor| < 0.50 -> 0
hold  = hold != 0 && timer != 0 && now >= timer && now - timer < hold
```

Hand-computed goldens:

| case | derivation | expected |
| --- | --- | --- |
| A1 over | 0.95 > 0.90 + 0.02 = 0.92 | true |
| A1 boundary | 0.92 == 0.90 + 0.02 (exact in IEEE double) | false |
| A1 negative | \|-0.95\| = 0.95 > \|-0.90\| + 0.02 | true |
| A2 threshold | 0.50 * 1.0 * 0.30 = 0.15; dq 0.10 < 0.15 | count 1 |
| A2 5th tick | counts 1,2,3,4 then 5 -> fault on the 5th | `{true, 0}` |
| A2 normal | dq 0.20 >= 0.15, id false | count unchanged |
| A2 clear | id_updated true, or dm 0.50 / 0.49 | count 0 |
| A3 | 0.50 <= 0.50 accepts; 0.51 rejects | as listed |
| A4 backoff | 10 * 0.75 = 7.5 | 7.5 |
| A4 zeroing | 0.6 * 0.75 = 0.44999999999999996 < 0.50 | 0.0 |
| A4 ramp-down | -10 * 0.5 = -5 | -5 |
| A4 boundary | \|1.0 * 0.5\| == 0.50 is not < 0.50 | 0.5 |
| A5 start | now 100 == timer 100, diff 0 < 3 | true |
| A5 edge in | 102 - 100 = 2 < 3 | true |
| A5 edge out | 103 - 100 = 3 == hold 3 | false |
| A5 no timer | timer 0 | false |
| A5 rollback | now 99 < timer 100 | false |

## Independent derivation for the verifier

Python evaluation of the spec formulas, not the implementation
(`python3 -I`):

```
A1 boundary: 0.90+0.02 = 0.92 == 0.92: True
A1 over: |0.95| > 0.90+0.02: True
A1 over neg: |-0.95| > |-0.90|+0.02: True
A2 threshold 0.50*1.0*0.30 = 0.15 | 0.10<: True | 0.15<: False | 0.20<: False
A2 dm=0.50 threshold 0.50*0.50*0.30 = 0.075
A3 dm=0.50 <= 0.50: True | dm=0.51 <= 0.50: False
A4 10*0.75 = 7.5 | 0.6*0.75 = 0.44999999999999996 | -10*0.5 = -5.0
A4 |0.45| < 0.50: True | |0.5| < 0.50: False
A5 now=100 timer=100 hold=3: (now-timer)<hold: True
A5 now=102 timer=100 hold=3: (now-timer)<hold: True
A5 now=103 timer=100 hold=3: (now-timer)<hold: False
```

Two values a verifier can derive independently: the A2 threshold
`0.50 * 1.0 * 0.30 = 0.15` (so `dq = 0.15` does not clear the strict `<`), and
the A5 boundary `103 - 100 == 3` is not active while `102 - 100 == 2` is.
`0.90 + 0.02 == 0.92` in IEEE double, so the A1 boundary is exact.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON            # rc=0
```

The ticket's build line uses `-j"$(nproc)"`; this run used `-j2` because four
cores are shared by three agents.

Red run (stub module, before the implementation):

```
$ cmake --build build --target test_iems_pf_safety -j2        # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_safety
                                                              # exit=8
[==========] tests: Running 8 test(s).
[ RUN      ] test_over_compensated
[A1] over(pf=0.94999999999999996, target=0.90000000000000002, deadband=0.02) -> 0 | expect 1 (0.95 > 0.90+0.02=0.92)
[  ERROR   ] --- 0 != 1
[  FAILED  ] test_over_compensated
[A2] dm=1 dq=0.10000000000000001 id=0 count_before=0 -> {fault=0, count=0} | expect {fault=0, count=1}
[  FAILED  ] test_noresp_increment_and_fault
[  FAILED  ] test_noresp_hold_and_clear
[  FAILED  ] test_noresp_bad_input
[  FAILED  ] test_pair_should_update
[  FAILED  ] test_apply_factor
[  FAILED  ] test_dispatch_hold
[  FAILED  ] test_property_10k
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 8 test(s), listed below: (all eight names above)
```

ctest form of the red run, rc=8:
`LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^test_iems_pf_safety$' --output-on-failure`
-> `140 - test_iems_pf_safety (Failed)`.

Green run (ticket acceptance command):

```
$ cmake --build build --target test_iems_pf_safety test_iems_pf_gain -j2
                                                              # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_safety|test_iems_pf_gain' --output-on-failure
                                                              # rc=0
1/2 Test #139: test_iems_pf_gain ................   Passed    0.00 sec
2/2 Test #140: test_iems_pf_safety ..............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 2
```

`test_iems_pf_safety` binary: `[  PASSED  ] 8 test(s).`, exit 0. Key lines:

```
[A2] tick 5: dm=1.0 dq=0.10 threshold=0.50*1.0*0.30=0.15 0.10<0.15 -> count 0 | expect count=0 fault=1
[A4] apply(q=0.59999999999999998, factor=0.75) -> 0 | expect 0 (0.6*0.75=0.45 < 0.50 -> 0)
[A5] hold(now=100, timer=100, hold=3) -> 1 | expect 1 (now == timer -> diff 0 < 3)
[A5] hold(now=103, timer=100, hold=3) -> 0 | expect 0 (diff 3 == hold -> inactive)
[A5] hold(now=99, timer=100, hold=3) -> 0 | expect 0 (clock rollback)
[A6] property 10k: noresp_ticks=3011 faults=31 clears=1976 hold_active=916
     hold_inactive=9084 counterexamples=0
     | expect 0 counterexamples, all classes exercised
```

The property loop evaluates the ticket rule directly as the reference on each
of 10k ticks and compares `{fault, count}` plus the stored count, the stored
range `[0,4]`, the fault-resets-count rule and the hold predicate. It reports
0 counterexamples and exercises every class (3011 no-response ticks, 31
faults, 1976 clears, both hold outcomes).

Logs: `/tmp/p5-03c-pf-safety-verify/red-configure.log`, `red-build.log`,
`red-test.log`, `red-ctest.log`, `green-build.log`, `green-test-output.log`,
`green-ctest.log`.

## Mutations (A7)

Each mutation is applied to the green implementation, the focused test is
rebuilt and run, then the file is restored with `git checkout --` and the
green run repeats. Every restore ended `[  PASSED  ] 8 test(s).` with
`restore test rc=0`.

| # | mutation | red result | log |
| --- | --- | --- | --- |
| a | no-response `dm > 0.50` -> `dm >= 0.50` | `test_noresp_hold_and_clear`, `test_property_10k`; exit 2 | `mutation-dm-ge.log` |
| b | `else if (id_updated \|\| dm <= 0.50)` -> `else if (dm <= 0.50)` (id_updated no longer clears) | `test_noresp_hold_and_clear`, `test_property_10k`; exit 2 | `mutation-id-no-clear.log` |
| c | hold `(now - timer) < hold` -> `<=` | `test_dispatch_hold`, `test_property_10k`; exit 2 | `mutation-hold-le.log` |
| d | apply-factor drops `\|r\| < 0.50 -> 0` | `test_apply_factor`; exit 1 | `mutation-factor-nozero.log` |

Restores: `mutation-<name>-restored.log` for each of the four. All logs under
`/tmp/p5-03c-pf-safety-verify/`.

## Guards (A8)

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
`/tmp/p5-03c-pf-safety-verify/guard-*.log`.

## Deviations and residuals

1. **Ticket rule 3 and invariant 2 conflict in one corner.** Rule 3 is an
   explicit else-if chain: a tick with `dm > 0.50` and
   `dq < 0.50*dm*0.30` increments before `id_updated` is consulted. Invariant
   2 says "`dm <= 0.50` 或 `id_updated` 必清零" unconditionally, which would
   clear instead. The implementation follows the explicit rule order
   (v3-like), and `test_noresp_hold_and_clear` pins two cases: `dm=2.0,
   dq=0.10, id=1` from 0 -> 1, and the same from 4 -> fault. The property
   reference uses the same rule order. If the invariant is the intent, swap
   the branches; the A2 acceptance vectors do not distinguish them (its
   `id_updated=true` case uses `dq=0.20`). Operator decision needed.

2. **`apply_factor` also zeroes a non-finite product.** The ticket says
   non-finite -> 0.0 and then `r = q_cmd * factor`. A finite overflow
   (`1e308 * 10 = Inf`) is treated as 0.0 as well, because dispatching an
   infinite command is never safe. Header documents it; `test_apply_factor`
   covers it. No other function changes behavior on non-finite products.

3. **Diff size is 520 inserted lines** across five files (`iems_pf_safety.h`
   88, `iems_pf_safety.c` 57, `test_iems_pf_safety.c` 370, two CMake lines).
   The ticket expects < 400 lines and asks for `/interrogate` before entering
   `feat/iems` above about 500. The excess is the per-case logs and the 10k
   property test the ticket requires. `/interrogate` was not run in this unit
   and is deferred to the landing step; this branch is not merged.

4. **Red commit amended once** for the property-generator defect described
   under Commits, before the implementation commit. Red output in this file is
   from the final test content against the stub.

5. **A1 boundary is exact.** `0.90 + 0.02 == 0.92` in IEEE double (verified
   above), so the strict-`>` boundary is tested without an ulp caveat.

6. Not run, per the ticket and the parent brief: full ctest, arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push, no
   merge. The module is not wired to the coordinator or app yet.

## Files

- `/tmp/iems-p5-03c-pf-safety/wt/cmd/iems/iems_pf_safety.h` (new interface)
- `/tmp/iems-p5-03c-pf-safety/wt/cmd/iems/iems_pf_safety.c` (new implementation)
- `/tmp/iems-p5-03c-pf-safety/wt/tests/test_iems_pf_safety.c` (new tests)
- `/tmp/iems-p5-03c-pf-safety/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-pf-safety/wt/tests/CMakeLists.txt` (add test target)

## Post-interrogation fix (2026-11-27)

The PF stack adversary found that `assert_float_equal(..., 1e-12)` casts to float, so a 1e-8 error in `apply_factor` still passed. Replaced the golden float assert with `assert_double_near` (double `fabs` compare at EPS 1e-12). Mutation `+1e-8` in the returned factor now fails `test_apply_factor`; restored green (`/tmp/p5-03c-pf-safety-verify/mutation-1e8*.log`).

## Post-interrogation test-teeth fix (2026-11-27)

The safety-loop adversary showed the composer's A8 delegates hold/over to these helpers, so three helper mutations stayed green at the composer level. Pinned them in the helper suite instead:
- hold: `timer=0, now=1, hold=3 -> false` (timer-zero guard).
- over: `pf=0.5, target=-0.9, deadband=0.02 -> false` (target magnitude is abs).
- noresp: `dm=1.0, dq=0.15` exact -> no increment (strict `<`).
Mutations removing the timer guard, dropping `fabs(target)`, and `dq '<' -> '<='` each fail the corresponding test; restored green (`/tmp/p5-03c-pf-safety-verify/mut-*.log`).
