# P5-03c-pf-gate verify: pure PF RUNNING gates

Unit goal. Add the pure module `iems_pf_gate` with the four v3 RUNNING gates
that run before the command math (v3 `strategy_pf_ctrl.c:38,726-768`). The
convergence exit returns `TO_STANDBY` and clears both timers. The dispatch
hold window returns `HOLD` and keeps the state. The settle gate seeds and
caps `settle_since_s` and returns `WAIT_SETTLE`, or `PROCEED` on timeout with
the timer kept. Settled or `|q| <= 0.1` clears the settle timer. Bad config
returns `BAD_CONFIG` with the state unchanged. No command math, allocation,
dispatch, gain update, state transition or clock is added.

Blast radius. `cmd/iems/iems_pf_gate.{h,c}`, `tests/test_iems_pf_gate.c`, and
the two CMake registrations. Existing PF modules are untouched.

Base `a54119e3` (`integration-night-2026-11-27`). Branch
`worktree-P5-03c-pf-gate`. Worktree `/tmp/iems-p5-03c-pf-gate/wt`.

## Commits

- Red `74396fa8ec1d7c176b08c14e8617bd154fe316ba`. Final interface header,
  stub module returning `PROCEED {0,0}`, A1-A9 tests, CMake registration.
- Green `b3882c20c6e1e48209199c64d89a361e78a768bb`. Implementation only.
- Evidence commit follows this file. Worktree clean; not pushed, not merged.

## Expected values derived from the spec, not the implementation

Rules from the ticket five-column spec and iems_v3
`strategy_pf_ctrl.c:38,726-768`:

```
1. in_band && !over_compensated && settled && landing_in_band
     -> TO_STANDBY, {hold_since, settle_since} = {0, 0}      (v3 :734-741)
2. hold_since != 0 && hold_s > 0 &&
   (now < hold_since || now - hold_since < hold_s)
     -> HOLD, state unchanged                                (v3 :749-752)
   else hold_since = 0
3. !settled && |q| > 0.1: settle_since = now when 0;
   (now < settle_since || now - settle_since < settle_max)
     -> WAIT_SETTLE, else PROCEED with settle_since kept     (v3 :755-765)
4. settled || |q| <= 0.1 -> settle_since = 0, PROCEED
5. rollback now < since: signed time_t difference is negative, so the gate
   stays closed and neither timer is cleared or refreshed
6. cfg/in NULL, settle_max 0, non-finite q -> BAD_CONFIG, state unchanged
```

Hand calculations for the ticket boundaries:

| case | derivation | expected |
| --- | --- | --- |
| A3 elapsed 1 | `101 - 100 = 1`; `1 < 3` | HOLD, hold 100 |
| A3 elapsed 3 | `103 - 100 = 3`; `3 < 3` is false (strict `<`) | PROCEED, hold 0 |
| A4 elapsed 14 | `114 - 100 = 14`; `14 < 15` | WAIT_SETTLE, settle 100 |
| A4 elapsed 15 | `115 - 100 = 15`; `15 < 15` is false (strict `<`) | PROCEED, settle kept 100 |
| A5 boundary | `|0.1| > 0.1` is false in IEEE double | PROCEED, settle 0 |
| A5 next ulp | `nextafter(0.1, 1) = 0.10000000000000002 > 0.1` | WAIT_SETTLE, settle 100 |
| A7 hold rollback | `100 < 200`, negative elapsed `< 3` | HOLD, hold kept 200 |
| A7 settle rollback | `100 < 200`, negative elapsed `< 15` | WAIT_SETTLE, settle kept 200 |

Independent arithmetic, run with Python `-I` in
`/tmp/p5-03c-pf-gate-verify/independent-boundaries.log`, not from the module:

```
$ python3 -I - <<'PY'
hold_s, settle_max = 3, 15
def hold(since, now):
    return since != 0 and (now < since or now - since < hold_s)
def settle(since, now):
    return since != 0 and (now < since or now - since < settle_max)
...
PY
A3 hold since=100 now=101 -> True (101-100=1 < 3)
A3 hold since=100 now=103 -> False (103-100=3, 3<3 false)
A4 settle since=100 now=114 -> True (114-100=14 < 15)
A4 settle since=100 now=115 -> False (115-100=15, 15<15 false)
A5 fabs(0.1) > 0.1 -> False (repr: 0.1 )
A5 nextafter(0.1,1) = 0.10000000000000002 > 0.1 -> True
A7 hold since=200 now=100 -> True (now < since)
A7 settle since=200 now=100 -> True (now < since)
```

The verifier still owes one independent derivation per
`AGENTS.md`「规格先行与独立预期」. The values above come from the ticket text
and plain integer and edge arithmetic, not from `iems_pf_gate_step`.

## Build and focused tests

Configure (ticket command):

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON      # rc=0
```

Red run before the implementation. Raw logs
`/tmp/p5-03c-pf-gate-verify/red-configure.log`, `red-build.log`,
`red-run.log`, `red-ctest.log`.

```
$ cmake --build build --target test_iems_pf_gate -j2      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_gate
                                                          # rc=8
[==========] tests: 9 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 8 test(s), listed below:
[  FAILED  ] test_convergence_exit
[  FAILED  ] test_over_compensated_blocks_standby
[  FAILED  ] test_hold_boundary
[  FAILED  ] test_settle_boundary
[  FAILED  ] test_first_tick_skip
[  FAILED  ] test_clock_rollback
[  FAILED  ] test_bad_config
[  FAILED  ] test_property_10k
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_gate' --output-on-failure              # rc=8
0% tests passed, 1 tests failed out of 1
```

`test_settle_cleared` is the single stub pass. Its expected `PROCEED {0,0}`
is what the stub returns for every input.

Green run. Raw logs `/tmp/p5-03c-pf-gate-verify/green-build.log`,
`green-run.log`, `green-ctest.log`.

```
$ cmake --build build --target test_iems_pf_gate -j2      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_gate
                                                          # rc=0
[==========] tests: 9 test(s) run.
[  PASSED  ] 9 test(s).
[A9] property 10k: PROCEED=3376 HOLD=1851 WAIT_SETTLE=3099 TO_STANDBY=1664 BAD_CONFIG=10
     rollback=4245 timeout=878 hold0=1995 q_skip=37 counterexamples=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R 'test_iems_pf_gate' --output-on-failure              # rc=0
1/1 Test #151: test_iems_pf_gate ................   Passed    0.05 sec
100% tests passed, 0 tests failed out of 1
```

The green run logs every tick with inputs, state, action and next state.
A-vector coverage:

| vector | cases | result |
| --- | --- | --- |
| A1 convergence exit + one-false AND cases | 5 | pass |
| A2 over-compensation blocks standby (settle and hold paths) | 3 | pass |
| A3 hold boundary 0, 1, 2, 3 s + hold over settle | 5 | pass |
| A4 settle seed, 14 s, 15 s timeout, after timeout, elapsed 0 | 5 | pass |
| A5 q = +0.1, -0.1, next ulp, 0.11 | 4 | pass |
| A6 settled and q-small clear the settle timer | 2 | pass |
| A7 hold rollback, settle rollback, both, hold_s 0 rollback | 4 | pass |
| A8 bad cfg/in/settle_max/NaN/Inf/-Inf/NULL state/hold_s 0 | 11 | pass |
| A9 property 10k ticks with 0 counterexamples | 10000 | pass |

## Mutations (A10)

Each mutation is applied to the green module, rebuilt, and run. The intended
test must fail. The file is then restored with `git checkout --`, rebuilt, and
must return to `[  PASSED  ] 9 test(s).` with rc=0. Runner
`/tmp/p5-03c-pf-gate-verify/run_mutations.py`. Logs `mutation-<name>.log`,
`mutation-<name>-restored.log`, diffs `mutation-<name>.diff`, summary
`mutation-results.txt`.

| # | mutation | red evidence | red rc | restore |
| --- | --- | --- | --- | --- |
| a | convergence exit drops `!over_compensated` | `test_over_compensated_blocks_standby` `3 != 0`, property `2080 != 0` | 3 | 9/9 rc=0 |
| b | hold `<` becomes `<=` | `test_hold_boundary` `1 != 0`, property `18 != 0` | 2 | 9/9 rc=0 |
| c | settle cap comparison always true | `test_settle_boundary` `2 != 0`, property `1292 != 0` | 2 | 9/9 rc=0 |
| d | `|q| > 0.1` exemption removed | `test_first_tick_skip` `2 != 0`, property `66 != 0` | 4 | 9/9 rc=0 |
| e | rollback treated as timeout (both gates) | `test_clock_rollback` `0 != 1`, property `1328 != 0` | 2 | 9/9 rc=0 |
| f | rollback refreshes `settle_since` | `test_clock_rollback` `100 != 200`, property `312 != 0` | 2 | 9/9 rc=0 |

All six restores ended `[  PASSED  ] 9 test(s).` with rc=0. The restored logs
also show the known `-DCOVERAGE=ON` libgcov timestamp warning at exit. It is a
coverage artifact of rebuilding the same `.gcda`, not a test failure.

## Guards (A11)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .   # rc=0
$ python3 ci/scripts/check_stack_usage.py --root .         # rc=0
$ python3 ci/scripts/check_alloc_null.py --root .          # rc=0
$ python3 ci/scripts/check_component_boundary.py --root .  # rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .     # rc=0
```

Last lines, raw logs `guard-check_*.log`:

```
[ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
[STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
[ALLOC_NULL_GUARD] No violations.
[COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
[PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
```

## Deviations and residuals

1. `hold_s == 0` plus clock rollback. Ticket rule 5 says `hold_since != 0`
   returns HOLD on rollback. Ticket rule 6 says `hold_s == 0` is legal and the
   hold period never takes effect, and its parenthetical "elapsed < 0
   impossible" is wrong under signed `time_t`. The implementation gives rule
   6 precedence and guards with `hold_s > 0`, so the hold gate never fires
   with `hold_s == 0`; a rollback tick can still return WAIT_SETTLE when the
   settle gate applies (`A7-hold-0-rollback`). v3 clamps `hold_time_s` into
   `[1, 30]` (`strategy_pf_ctrl.c:117-119`), so no v3-reachable state differs.
   The ticket and header now state this scoping.

2. Diff size. 661 inserted lines across five files (`iems_pf_gate.c` 52,
   `iems_pf_gate.h` 96, `test_iems_pf_gate.c` 509, two CMake lines). The
   ticket expects `< 300` and `/interrogate` triggers above about 500 lines.
   The excess is the required A1-A9 per-tick logging plus the 10k property
   test. The branch is not merged.

3. Zero state timers. `hold_since_s == 0` and `settle_since_s == 0` are the
   v3 sentinels. A tick at `now_s == 0` that seeds the settle timer still
   reads as "not waiting" on the next tick, exactly the v3 sentinel behavior.
   The property test includes `now_s == 0`.

4. BAD_CONFIG precedence. Validation runs before the convergence exit, so
   four true conditions with a NaN command return `BAD_CONFIG`, not
   `TO_STANDBY` (ticket rule 6; `A8-q-nan` has all four true).

5. Root evidence file. The base tree `a54119e3` tracks `verify.md` from the
   EV-trigger slice. This branch replaces it with the gate evidence, following
   the sibling slice convention. The EV-trigger evidence remains on its own
   branch and in `/tmp/p5-03c-ev-trigger-verify/`.

6. Not run, per the ticket and the parent brief. Full ctest, other arch gates,
   ASAN/UBSAN/TSAN, fanalyzer, v3 trace parity, and anything under
   `/home/edge/EdgeC` beyond the `git worktree add`. No push, no merge.

## Files

- `/tmp/iems-p5-03c-pf-gate/wt/cmd/iems/iems_pf_gate.h` (new interface)
- `/tmp/iems-p5-03c-pf-gate/wt/cmd/iems/iems_pf_gate.c` (new implementation)
- `/tmp/iems-p5-03c-pf-gate/wt/tests/test_iems_pf_gate.c` (new tests)
- `/tmp/iems-p5-03c-pf-gate/wt/cmd/iems/CMakeLists.txt` (add source)
- `/tmp/iems-p5-03c-pf-gate/wt/tests/CMakeLists.txt` (add test target)
- `/tmp/p5-03c-pf-gate-verify/` (red, green, guard, mutation and independent
  arithmetic logs)

## Fix round 2026-11-28: property-generator coverage

Interrogation found no module defect (2.73M-case differential, 0 mismatches)
but confirmed two blind spots in the A9 generator:

- It never emitted `in_band=false` (the LCG parity fixed the bit), so the
  property alone did not kill a mutation that drops the `in_band` term.
- It never emitted `elapsed == settle_max_s`, so it did not kill `<` -> `<=`.

The generator now forces `in_band=false` every 5th tick (2023 ticks in the
run) and an exact settle-cap tick every 11th tick when a timer is armed.
Both previously surviving mutants now fail `test_property_10k` in addition to
their direct tests:

```
m20_drop_in_band   FAILED test_convergence_exit, test_property_10k
m17_settle_le      FAILED test_settle_boundary, test_property_10k
restored 9/9 rc=0
```

Also scoped the ticket/header `hold_s == 0` + rollback wording: the hold gate
never fires, but the settle gate may still return WAIT_SETTLE. Documented that
`now_s` must be >= 1 because 0 is the sentinel. Module code unchanged. Logs
under `/tmp/p5-03c-pf-gate-verify/fix-coverage-*.log` and
`mutation-coverage-*.log`.
