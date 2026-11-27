# P5-03c-pf-safety-loop verify: pure RUNNING safety order composer

Unit goal: add the pure `iems_pf_safety_step`, which composes the v3 RUNNING
safety order for one control cycle, hold -> no-response -> over-compensation
backoff -> normal, and returns the typed action, the fault/backoff/hold flags,
`q_cmd_next` and the no-response count. HOLD freezes the counter, FAULT leaves
it 0, BACKOFF happens only when over-compensated and `|cmd| > 0.50`. No
allocation, gain update, state-machine transitions, clock reads or IO.

Blast radius: new `cmd/iems/iems_pf_safety_loop.{h,c}` and
`tests/test_iems_pf_safety_loop.c`, plus one source line in
`cmd/iems/CMakeLists.txt` and four test lines in `tests/CMakeLists.txt`.
`iems_pf_safety.{h,c}`, `iems_pf_gain.{h,c}`, `iems_pf_alloc.{h,c}` and
`iems_pf_decision.{h,c}` are untouched in the delivered diff.

Base: `interrogate-P5-03c-pf-stack` `0be2d73b`. Branch
`worktree-P5-03c-pf-safety-loop`.

## Commits

- Red: `cb91a10c27c5c0cbfd55dfade9a440fe168380a4` (final interface header,
  BAD_CONFIG stub, full behavior tests, both CMake registrations).
- Green: `666fba863c2ef2063dfe5b2263ae7e542c3ede98` (implementation only).

## Spec ambiguities and choices

1. **Signature.** 业务规则 1 writes a four-argument form with an `out`
   parameter; 数据形状 writes `iems_pf_safety_decision_t
   iems_pf_safety_step(state, cfg, in)`. The data-shape contract wins (the
   unit goal also says "returning"), and the implementation returns the
   decision struct. Changing to an out-pointer is mechanical if the operator
   prefers the four-argument form.
2. **`hold_s > 30`.** The ticket marks this with a question mark and notes
   that v3's fallback to 3 s is the caller's job. Implemented as
   `BAD_CONFIG` so an unsanitized config fails loudly; `hold_s == 30` is
   accepted and pinned by a boundary test. The alternative is to drop the
   upper bound and let the hold helper interpret the raw value; that is one
   condition in `cfg_valid` plus one A7 case.
3. **Count reported on BAD_CONFIG / INACTIVE.** The decision reports
   `safety->noresp_count` because the spec says `out->noresp_count` is the
   count after the tick and the state is unchanged (0 when `safety` is NULL).
4. **Validation precedence.** BAD_CONFIG wins over `running == false`, since
   the business rules list validation first; a test case pins it.
5. **Constants.** The 0.50 command gate uses `IEMS_PF_MIN_ABS_Q` from
   `iems_pf_safety.h`; the 0.75 factor is caller-provided via
   `cfg.backoff_factor`, as the ticket says.

## Expected values derived from the spec, not the implementation

Rules from the ticket five-column spec
(`/home/edge/migration/p5-03c-pf-safety-loop-2026-11-27.md`) and iems_v3
`strategy_pf_ctrl.c:749-752,774-792,805-817`:

```
order  INACTIVE -> HOLD -> FAULT -> BACKOFF -> NORMAL
hold   hold_s != 0 && timer != 0 && now >= timer && now-timer < hold_s
noresp dm > 0.50 && dq < 0.50*dm*0.30 -> count++ (5th -> fault, count 0)
       else id_updated || dm <= 0.50 -> count 0
over   |pf| > |pf_target| + pf_deadband              (strict >)
back   over && |q_cmd_model| > 0.50
apply  q*factor; |q*factor| < 0.50 -> 0
```

Hand-computed goldens:

| case | derivation | expected |
| --- | --- | --- |
| A1 | `running=false` with hold, over-compensation and no-response all true | INACTIVE, q 0, count 3 unchanged |
| A2 | hold `102-100 = 2 < 3`; noresp would give `dm 1.0, dq 0 < 0.15` | HOLD, q 1.0, count 3 frozen |
| A2 edge | `103-100 = 3 == hold` -> not holding; noresp runs | NORMAL, q 1.0, count 1 |
| A3 | `dm 1.0, dq 0.0`; threshold `0.50*1.0*0.30 = 0.15`; counts 1,2,3,4 | ticks 1-4 NORMAL count `i` |
| A3 5th | count `5 >= 5` -> count 0, fault | FAULT, q 0, count 0 |
| A3 next | count reset, the conditions count again | NORMAL, count 1 |
| A4 | `0.95 > 0.90+0.02 = 0.92`; `8 > 0.50`; `8*0.75 = 6.0` | BACKOFF, q 6.0 |
| A5 | `|0.4| > 0.50` false, `|0.5| > 0.50` false (strict) | NORMAL, q 0.4 / 0.5 / -0.5 |
| A5 0.51 | `|0.51| > 0.50` true; `0.51*0.75 = 0.3825 < 0.50` | BACKOFF, q 0.0 |
| A5 4.0 | `4*0.75 = 3` | BACKOFF, q 3.0 |
| A5 band | `|0.92| > 0.92` false (strict) | NORMAL, q 8.0 |
| A6 | in band, no hold, no fault | NORMAL, q `cmd` |
| A7 | NULL, NaN/Inf sample, bad target/deadband, factor 0/negative/NaN/Inf, `hold_s 31` | BAD_CONFIG, q 0, state count unchanged |
| A7 hold max | `hold_s 30`, `129-100 = 29 < 30` | HOLD |
| A8 | 10k ticks, scripted no-response blocks plus random combinations and injected invalid ticks | 0 counterexamples, every class exercised |

## Independent derivation for the verifier

`python3 -I` evaluation of the spec formulas, not the implementation:

```
A4 over : True | 0.90+0.02 = 0.92
A4 gate : True | 8*0.75 = 6.0 | |6| >= 0.5: True
A3 dm=1 dq=0 threshold=0.14999999999999999 noresp=True
   tick 1 count 1 fault False
   tick 2 count 2 fault False
   tick 3 count 3 fault False
   tick 4 count 4 fault False
   tick 5 count 0 fault True
A5 |0.4|>0.5: False | |0.5|>0.5: False | 0.51*0.75 = 0.3825 | <0.5: True
A2 hold: 102-100 = 2 < 3: True | count stays 3
A7 hold_max: 129-100 = 29 < 30: True | 31 > 30: True
A1/A2 over: 0.95 > 0.92: True
A5 band: |0.92| > 0.92: False
```

Two values a verifier can independently derive: A4 `8 * 0.75 = 6.0` (and the
`0.90 + 0.02 = 0.92` strict boundary), and A3's fifth consecutive no-response
tick, which resets the count to 0 and reports FAULT.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON            # rc=0
```

The ticket's build line uses `-j"$(nproc)"`; every run here used `-j2` because
four cores are shared by three agents. Logs are in
`/tmp/p5-03c-pf-safety-loop-verify/`.

Red run (stub returns BAD_CONFIG, before the implementation):

```
$ cmake --build build --target test_iems_pf_safety_loop test_iems_pf_safety -j2
                                                              # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_safety_loop
                                                              # rc=8
[==========] tests: Running 8 test(s).
[A1] running=0 ... -> action=BAD_CONFIG q_next=0 count=0 ... state_count=3
    expect action=INACTIVE q_next=0 count=3 ...
[  FAILED  ] test_inactive
...
[  FAILED  ] tests: 8 test(s), listed below:
[  FAILED  ] test_inactive
[  FAILED  ] test_hold_priority
[  FAILED  ] test_noresp_fault
[  FAILED  ] test_backoff
[  FAILED  ] test_backoff_threshold
[  FAILED  ] test_normal
[  FAILED  ] test_bad_config
[  FAILED  ] test_property_10k

 8 FAILED TEST(S)
```

The ctest form of the red run, rc=8, lists
`142 - test_iems_pf_safety_loop (Failed)`.

Green run (ticket acceptance command):

```
$ cmake --build build --target test_iems_pf_safety_loop test_iems_pf_safety -j2
                                                              # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_safety_loop|test_iems_pf_safety' --output-on-failure
                                                              # rc=0
1/2 Test #141: test_iems_pf_safety ..............   Passed
2/2 Test #142: test_iems_pf_safety_loop .........   Passed
100% tests passed, 0 tests failed out of 2
```

Direct run of the new test, rc=0:

```
[A3] ... tick 5 -> action=FAULT q_next=0 count=0 flags{fault=1 backoff=0 hold=0} state_count=0
[A4] ... pf=0.94999999999999996 cmd=8 ... -> action=BACKOFF q_next=6 count=0 ...
[A5] ... cmd=0.40000000000000002 ... -> action=NORMAL q_next=0.40000000000000002 ...
[A5] ... cmd=0.5 ... -> action=NORMAL q_next=0.5 ...
[A5] ... cmd=0.51000000000000001 ... -> action=BACKOFF q_next=0 ...
[A8] property 10k: classes INACTIVE=882 NORMAL=6387 HOLD=1220 BACKOFF=1209
     FAULT=209 BAD_CONFIG=93 counterexamples=0 | expect 0 counterexamples, every class exercised
[  PASSED  ] 8 test(s).
```

## Guards (A10)

All five rc=0:

```
python3 ci/scripts/check_no_dynamic_memory.py --root .   # rc=0
  [ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
python3 ci/scripts/check_stack_usage.py --root .         # rc=0
  [STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
python3 ci/scripts/check_alloc_null.py --root .          # rc=0
  [ALLOC_NULL_GUARD] No violations.
python3 ci/scripts/check_component_boundary.py --root .  # rc=0
  [COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
python3 ci/scripts/check_plane_isolation.py --root .     # rc=0
  [PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
```

## Mutations (A9)

Each mutation was applied alone, the focused new test was rebuilt and run, and
the tree was restored with `git checkout` before the next one. Four mutations,
one more than the required three. Logs:
`/tmp/p5-03c-pf-safety-loop-verify/mutation-*.log`.

| # | mutation | red evidence | restored |
| --- | --- | --- | --- |
| (a) | hold check moved after the no-response step | rc=3; `[A2] -> action=HOLD ... count=4 state_count=4`, expected count 3; `test_hold_priority` FAILED | rc=0 |
| (b) | command gate `>` changed to `>=` | rc=2; `[A5] cmd=0.5 -> action=BACKOFF q_next=0`, expected NORMAL 0.5; property 285 counterexamples | rc=0 |
| (c) | helper fault branch no longer resets the count | rc=2; `[A3] tick 5 -> action=FAULT ... count=5 state_count=5`, expected 0; property 505 counterexamples | rc=0 |
| (d) | backoff factor hardcoded 0.5 | rc=3; `[A4] cmd=8 -> action=BACKOFF q_next=4`, expected 6; `test_backoff` FAILED | rc=0 |

Mutation (c) temporarily edited `cmd/iems/iems_pf_safety.c` (removed
`count = 0;`) because the reset lives in the upstream helper. It was restored
immediately; the delivered diff does not touch that file. After the last
restore, both focused tests pass (ctest rc=0, 2/2) and `git status` is empty.

The four reds also show the tests are independent of the implementation:
each mutation breaks a different acceptance case, and the property model
catches the two that also violate the composition rules.

## Deviations and residuals

- The diff is 662 insertions (93 header, 62 source, 502 test, 5 CMake) against
  the ticket's "expected < 400 lines". The test file carries A1-A8, per-tick
  logging and the 10k spec model; no production code exists beyond the ticket
  contract. No test was dropped to hit the line estimate.
- `hold_s > 30` -> BAD_CONFIG is the stricter reading of a question-marked
  rule; see "Spec ambiguities" for the alternative.
- The package composes helpers only. It does not allocate, update gain, move
  the decision state machine, or perform IO; the caller still owns the clock,
  the allocation and the RUNNING entry/exit.
- Not run, per the batch rules: full ctest, architecture gates, ASAN,
  fanalyzer, and anything in `/home/edge/EdgeC`. TSAN remains WSL-blocked.
- Not in scope: v3 trajectory comparison (P0-04a), coordinator/app wiring,
  and AGENTS.md changes. Nothing was pushed or merged.

## Files

- `/tmp/iems-p5-03c-pf-safety-loop/wt/cmd/iems/iems_pf_safety_loop.h` (new interface)
- `/tmp/iems-p5-03c-pf-safety-loop/wt/cmd/iems/iems_pf_safety_loop.c` (new implementation)
- `/tmp/iems-p5-03c-pf-safety-loop/wt/tests/test_iems_pf_safety_loop.c` (new tests)
- `/tmp/iems-p5-03c-pf-safety-loop/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-pf-safety-loop/wt/tests/CMakeLists.txt` (add test target)
