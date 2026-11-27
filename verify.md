# P5-03c-pf-gain verify: pure PF plant-gain, landing and settle module

Unit goal: add the pure module `iems_pf_gain` with the v3 delta-method gain
update (`|dm| >= 0.15`, `g_raw` in `[0.5, 2.0]`, alpha 0.2 low-pass, initial
1.0), the v3 effective-gain branch, landing prediction, and the settle tracker
(EPS 0.5, N = 3). No PID, allocation, ramp or decision-state changes.

Blast radius: `cmd/iems/iems_pf_gain.{h,c}`, `tests/test_iems_pf_gain.c`, and
the two CMake registrations. `iems_pf_decision.{h,c}` is untouched.

Base: `feat/iems` `58c2998b`. Branch `worktree-P5-03c-pf-gain`.

## Commits

- Red: `fe677e2b97e63b3c25b6f493daed2ba24beb841a` (test + final interface
  header + stub module + CMake registration; the module behavior is the stub).
- Green: `7520b2ca9c65c1f75f95d813d1f1c6ee4e8e24c4` (implementation and the
  A8 vector fix described under Deviations).

## Expected values derived from the spec, not the implementation

Formulas from the ticket five-column spec and iems_v3
`strategy_pf_ctrl.c:33-36,224-250,551-580,948`:

```
dm    = q_cmd_model - q_cmd_model_prev
dq    = q_pcc - q_pcc_prev
g_raw = -dq / dm
G_new = 0.20 * g_raw + 0.80 * G_old
G_eff = ever ? max(G, 0.50) : 2.00
land  = (q_pcc + q_last_cmd - G_eff * q_cmd_model) * sigma
settle: 3 consecutive |q_pcc - q_prev| < 0.50 after the first sample
```

Hand-computed goldens:

| case | derivation | expected |
| --- | --- | --- |
| A1 init | v3 initial gain 1.0 (:948); never identified | G=1.0, ever=false, effective=2.0 |
| A2 first ID | dm=1.0, dq=-0.9, g_raw=0.9; G=0.2*0.9+0.8*1.0=0.18+0.80 | G=0.98, effective=0.98 |
| A3 | dm=0.149 rejects; dm=0.15 accepted (v3 strict `<`); dm=0 rejects | gate |
| A4 low edge | g_raw=0.50; G=0.2*0.50+0.8*1.0=0.10+0.80 | G=0.90 |
| A4 high edge | g_raw=2.00; G=0.2*2.00+0.8*1.0=0.40+0.80 | G=1.20 |
| A6 | G=0.4 clamps to 0.5; G=0.5 stays 0.5; G=1.5 stays 1.5; non-finite -> 0.5 | as listed |
| A7 | (10 + 5 - 0.98*6) = 15 - 5.88 | 9.12 |
| A7 mirrored | sigma=-1 | -9.12 |
| A7 pre-ID | G_eff=2.00: (10 + 5 - 2.00*6) = 15 - 12 | 3.00 |

A8 sequence, with `prev` after each step:

| q | diff from prev | count | settled |
| --- | --- | --- | --- |
| 0.0 (first) | seed | 0 | no |
| 0.4 | 0.4 | 1 | no |
| 0.9 | **exactly 0.5** (0.9 - 0.4 == 0.5 in IEEE double) | 0 | no |
| 0.9 | 0 | 1 | no |
| 0.9 | 0 | 2 | no |
| 0.9 | 0 | 3 | yes |
| > 0.50 jump (test uses 1.5) | 0.6 | 0 | no |

The exact-0.5 boundary is valid in IEEE double because `0.9 - 0.4 == 0.5`
exactly; Python confirms `repr(0.9-0.4) == '0.5'`.

## Independent derivation for the verifier

- A2: `G = 0.20 * (-(-0.9)/1.0) + 0.80 * 1.0 = 0.18 + 0.80 = 0.98`.
  `effective = max(0.98, 0.50) = 0.98`.
- A7: `landing = (10 + 5 - 0.98*6) * 1 = 15 - 5.88 = 9.12`; with `sigma = -1`,
  `-9.12`; before the first identification `G_eff = 2.00`, so
  `(10 + 5 - 12) * 1 = 3.00`.
- A8 last step: the ticket's literal `1.4` after `0.9` is `0.4999999999999999`
  in IEEE double (one ulp below 0.50), not exactly 0.50. Python confirms:
  `repr(1.4-0.9) == '0.4999999999999999'` and `(1.4-0.9) < 0.5` is `True`.
  The implementation's strict `<` therefore counts it; the exact 0.50
  boundary is covered by 0.4 -> 0.9 instead. See Deviations.

Independent Python evaluation of the spec formulas (not the implementation):

```
$ python3 -I -c "..."
0.9-0.4 repr: 0.5 == 0.5: True  <0.5: False
1.4-0.9 repr: 0.4999999999999999 == 0.5: False  <0.5: True
1.5-0.9 repr: 0.6  <0.5: False
G A2: 0.9800000000000001
landing A7: 9.120000000000001 -9.120000000000001 3.0
```

The goldens above are decimal math; the logged double results differ only in
the last ulp (`0.9800000000000001`, `9.120000000000001`), inside the test EPS
of `1e-12`.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON            # rc=0
```

Build with `-j2` because four cores are shared by three agents.

Red run (stub module, before the implementation):

```
$ cmake --build build --target test_iems_pf_gain -j2          # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_gain
                                                              # exit=1
[==========] tests: Running 10 test(s).
[A1] init -> {G=0 ever=0 still=0 prev=0 have_prev=0} effective=0 | expect {1.0,0,0,0,0} effective 2.0 (v3 :948, :243-246)
[  ERROR   ] --- 0.0000000000 != 1.0000000000
[  FAILED  ] test_init
...
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 9 test(s), listed below:
[  FAILED  ] test_init
[  FAILED  ] test_first_identification
[  FAILED  ] test_dm_threshold
[  FAILED  ] test_gain_clamp
[  FAILED  ] test_bad_inputs
[  FAILED  ] test_effective
[  FAILED  ] test_landing
[  FAILED  ] test_settle
[  FAILED  ] test_property_10k
```

`test_settle_bad_input` is the one stub pass: it asserts a no-op, which the
stub vacuously satisfies. The ctest form of the red run, rc=8:
`LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^test_iems_pf_gain$' --output-on-failure`.
Raw logs: `/tmp/p5-03c-pf-gain-verify/red-ctest.log`,
`/tmp/p5-03c-pf-gain-verify/red-build.log`.

Green run (ticket acceptance commands):

```
$ cmake --build build --target test_iems_pf_gain test_iems_pf_decision -j2
                                                              # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_gain|test_iems_pf_decision' --output-on-failure
                                                              # rc=0
1/2 Test #138: test_iems_pf_decision ............   Passed    0.00 sec
2/2 Test #139: test_iems_pf_gain ................   Passed    0.00 sec
100% tests passed, 0 tests failed out of 2
```

`test_iems_pf_gain` reports 10/10 cases passed. Property line:

```
[A9] property 10k: accepted=953 rejected=9047 settled_ticks=731
     G_range=[0.82495685027816612, 1.6142122185507286] counterexamples=0
```

0 counterexamples for: gain in `[0.5, 2]`, finite gain, `gain_ever_id`
monotone, the low-pass recurrence, a rejected update leaving every field
unchanged, and `settled` equal to three consecutive finite deltas `< 0.50`.
Raw logs: `/tmp/p5-03c-pf-gain-verify/green-build.log`,
`/tmp/p5-03c-pf-gain-verify/green-ctest.log`,
`/tmp/p5-03c-pf-gain-verify/green-test-output.log`,
`/tmp/p5-03c-pf-gain-verify/final-build.log`,
`/tmp/p5-03c-pf-gain-verify/final-ctest.log`.

## Mutations (A10)

Each mutation is applied to the green implementation, the focused test is
rebuilt and run, then the file is restored with `git checkout --` and the
green run repeats. Every restore ended `[  PASSED  ] 10 test(s). exit=0`.

| # | mutation | red result | log |
| --- | --- | --- | --- |
| a | `fabs(dm) < DM_MIN` -> `<=` | `test_dm_threshold` failed (A3: dm=0.15 rejected), exit=1 | `mutation-dm-boundary.log`, restore `mutation-dm-boundary-restored.log` |
| b | low-pass removed (`plant_gain_id = g_raw`) | `test_first_identification` (0.9 vs 0.98), `test_gain_clamp`, `test_property_10k`, exit=3 | `mutation-no-lowpass.log`, restore `mutation-no-lowpass-restored.log` |
| c | settle `fabs(diff) < EPS` -> `<=` | `test_settle` (exact 0.5 counted: still=2 vs 0), `test_property_10k`, exit=2 | `mutation-settle-le.log`, restore `mutation-settle-le-restored.log` |
| d | effective ignores `gain_ever_id` | `test_init`, `test_effective` (1.0 vs 2.0), `test_landing` (9 vs 3), exit=3 | `mutation-effective-noever.log`, restore `mutation-effective-noever-restored.log` |

All logs are under `/tmp/p5-03c-pf-gain-verify/`.

## Guards (A11)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .      # rc=0
$ python3 ci/scripts/check_stack_usage.py --root .            # rc=0
$ python3 ci/scripts/check_alloc_null.py --root .             # rc=0
$ python3 ci/scripts/check_component_boundary.py --root .     # rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .        # rc=0
```

Last lines: `[ZERO_DYNAMIC_MEMORY_GUARD] No new violations.`,
`[STACK_USAGE_GUARD] No new violations.`, `[ALLOC_NULL_GUARD] No violations.`,
`[COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none`,
`[PLANE_ISOLATION_GUARD] No new violations.` Raw logs:
`/tmp/p5-03c-pf-gain-verify/guard-*.log`.

## Deviations and residuals

1. **A8 literal 1.4 after 0.9 does not hold in IEEE double.** `1.4 - 0.9 =
   0.4999999999999999`, one ulp below 0.50, so the strict `<` rule counts it
   (`still_count` would go 3 -> 4 and stay settled); the ticket expects 0 and
   not settled. The rule itself is unambiguous and matches v3 (`fabs(...) <
   PF_PCC_SETTLE_EPS`), so the implementation keeps the strict comparison. The
   test proves the exact-0.50 boundary with `0.9 - 0.4 == 0.5` (count stays
   0), and proves the reset with a 0.6 jump (test uses 1.5) -> count 0, not
   settled. This is a ticket test-vector defect, not an implementation choice.
   Options the operator can pick: keep this repo derivation (recommended), or
   amend the ticket to use values whose difference is exactly 0.5.

2. **`update(NULL, ...)` returns false**, documented in the header. The ticket
   specifies NULL handling for `effective`, `predict_landing`, `settle_track`
   and `settled` but not for `update`; the guard keeps the public surface
   consistent with those four. No caller relies on it yet.

3. **Diff size is 612 inserted lines** across five files (`iems_pf_gain.c` 70,
   `iems_pf_gain.h` 95, `test_iems_pf_gain.c` 442, two CMake lines). This
   exceeds the ticket's ~500-line `/interrogate` threshold, almost entirely
   from the required A1-A9 cases plus per-case logs and the 10k property test.
   The threshold applies before entering `feat/iems`; this branch is not
   merged.

4. `-DCOVERAGE=ON` emitted one `libgcov` timestamp warning when the stale
   stub `.gcda` met the implementation build. The file was removed before the
   recorded runs; final logs contain no gcov warning.

5. Not run, per the ticket and the parent brief: full ctest, arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, anything under `/home/edge/EdgeC`. No push, no
   merge.

## Files

- `/tmp/iems-p5-03c-pf-gain/wt/cmd/iems/iems_pf_gain.h` (new interface)
- `/tmp/iems-p5-03c-pf-gain/wt/cmd/iems/iems_pf_gain.c` (new implementation)
- `/tmp/iems-p5-03c-pf-gain/wt/tests/test_iems_pf_gain.c` (new tests)
- `/tmp/iems-p5-03c-pf-gain/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-pf-gain/wt/tests/CMakeLists.txt` (add test target)

## Post-interrogation fix (2026-11-27)

The PF stack adversary found that the tests' `assert_float_equal(..., 1e-12)` casts both operands to float, so a 1e-8 error in `effective`/`landing` still passed. Replaced every golden float assert in this file with `assert_double_near` (double `fabs` compare at EPS 1e-12). Mutation `+1e-8` in `iems_pf_gain_effective` now fails `test_effective` and `test_landing`; restored green (`/tmp/p5-03c-pf-gain-verify/mutation-1e8*.log`). Also corrected the header's settle attribution: the first-sample seeding is this module's ticket rule, not v3 (v3 starts prev_q at 0 and can count a first zero sample).
