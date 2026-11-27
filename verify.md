# P5-03c slice EV-setpoints verify: pure v3 setpoint mapping (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-setpoints/wt`, branch
`worktree-P5-03c-ev-setpoints`, base `integration-night-2026-11-27`
`b51a4c38`. Not pushed, not merged. New files only: the module header and
source, the test, and one registration block in each of the two CMakeLists.
No existing module is touched.

- Red commit `2cb5fbec`: contract header, stub returning OK without writing,
  A1-A6 tests including the 10k property case, both CMake registrations.
- Green commit `d606ed2b`: the mapping implementation.
- Comment fix `24234559`: v3 sub-line references corrected, no behavior
  change; focused run green again.
- This verify file is committed after `24234559`. It replaces the tracked
  EV-alloc-base `verify.md` inherited from `b51a4c38`; that slice's evidence
  remains in git history.

## Goal

Migrate the decision half of live v3 EV charging-pile power control into one
pure `iems_ev_setpoints_plan(io)`: given each pile's `valid`, `offline`,
`assigned_kw`, `rated_kw` and `offline_power_kw`, plus whether control is
enabled, report per pile whether to write SET_POWER and with what kW. The
caller keeps the device write. Allocation, strategy, base, IO, device
writes, threads, config and coordinator wiring stay out.

## Live v3 source and mapping

`/home/edge/iems_v3/src/ems/evhub_management.c`:

- `:704-717` `set_dc_charger_power`, the control-enabled write:
  - `:708-711` valid and not offline: write `assigned_power`.
  - `:712-715` valid and offline: write `offline_power`.
  - no else: invalid piles are not written.
- `:719-735` `set_dc_charger_to_rated_power`, the NO_STRATEGY write:
  - `:724-729` valid and not offline: write `rated_power`.
  - `:730-733` valid and offline: write `offline_power`.
  - no else: invalid piles are not written.

The EdgeC mapping keeps both arms and both offline arms:

| pile | control enabled | write | value |
| --- | --- | --- | --- |
| valid, online | true | true | `assigned_kw` |
| valid, online | false | true | `rated_kw` |
| valid, offline | either | true | `offline_power_kw` |
| invalid | either | false | 0 |

## Data shape

`iems_ev_setpoint_pile_t` carries `valid`, `offline`, `assigned_kw`,
`rated_kw`, `offline_power_kw`. `iems_ev_setpoints_io_t` carries
`control_enabled`, the read-only pile array and `count`, and the output
arrays `write` and `value_kw`. `IEMS_EV_SETPOINTS_MAX_PILES` is 30, from
`docs/design/strategy-classification.tsv` `ev_allocation`: 120 points/cycle
at 2 reads + 2 writes per pile, at most 30 piles. The function has no
state, no allocation and no local arrays.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-setpoints/wt`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_setpoints -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_setpoints' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_setpoints

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

Configure rc=0 (`red-configure.log`). Build rc=0 with zero compiler
warnings in both the red and green builds.

### Red first (`2cb5fbec`, stub returns OK and writes nothing)

Direct run rc=6, focused ctest rc=8, 6 of 6 tests fail:

```
[==========] tests: Running 6 test(s).
A6 property cases=10000 failing_cases=6666 failures=465201
[==========] tests: 6 test(s) run.
[  PASSED  ] 0 test(s).
 6 FAILED TEST(S)
```

Raw: `/tmp/p5-03c-ev-setpoints-verify/red-build.log`, `red-direct.log`,
`red-ctest.log`.

### Green (`d606ed2b`, rerun at `24234559`)

Direct rc=0 and focused ctest rc=0, 6 of 6 tests pass:

```
Test #161: test_iems_ev_setpoints ...........   Passed    0.01 sec
100% tests passed, 0 tests failed out of 1
```

```
[==========] tests: 6 test(s) run.
[  PASSED  ] 6 test(s).
A6 property cases=10000 failing_cases=0 failures=0
```

Raw: `green-build.log`, `green-direct.log`, `green-ctest.log`,
`final-build.log`, `final-ctest.log`. Repeated direct runs under
`-DCOVERAGE=ON` print a benign gcov note
(`overwriting an existing profile data with a different timestamp`); the
exit code stays 0 and the focused ctest result is unaffected.

The fixed vectors print per-pile inputs and outputs:

```
A1 control=1 count=3
  pile[0] valid=1 offline=0 assigned=7.000 rated=22.000 offline_power=0.000 -> write=1 value=7.000
  pile[1] valid=1 offline=1 assigned=7.000 rated=22.000 offline_power=3.000 -> write=1 value=3.000
  pile[2] valid=0 offline=0 assigned=7.000 rated=22.000 offline_power=3.000 -> write=0 value=0.000
A2 control=0 count=3
  pile[0] valid=1 offline=0 assigned=7.000 rated=22.000 offline_power=0.000 -> write=1 value=22.000
  pile[1] valid=1 offline=1 assigned=7.000 rated=22.000 offline_power=3.000 -> write=1 value=3.000
  pile[2] valid=0 offline=0 assigned=7.000 rated=22.000 offline_power=3.000 -> write=0 value=0.000
A3 control=1 count=1
  pile[0] valid=1 offline=0 assigned=0.000 rated=22.000 offline_power=0.000 -> write=1 value=0.000
A4 control=0 count=1
  pile[0] valid=1 offline=1 assigned=7.000 rated=22.000 offline_power=3.000 -> write=1 value=3.000
```

## Independent expectations (hand calculation)

Derived from the ticket rules and the v3 lines above, before looking at any
implementation output.

A1, control enabled:

- pile 0: valid, online. Rule says write `assigned`; `assigned=7`, so
  `write=true, value=7`.
- pile 1: valid, offline. Rule says write `offline_power` regardless of
  control; `offline_power=3`, so `write=true, value=3`.
- pile 2: invalid. v3's if-chains have no else, so `write=false, value=0`.
- Expected `{(true,7), (true,3), (false,0)}`.

A2, control disabled:

- pile 0: valid, online, NO_STRATEGY arm writes `rated`; `rated=22`, not
  `assigned=7`, so `write=true, value=22`.
- pile 1: valid, offline; `offline_power=3` in both modes, so
  `write=true, value=3`.
- pile 2: invalid, `write=false, value=0`.
- Expected `{(true,22), (true,3), (false,0)}`.

A3, control enabled, valid online, `assigned=0`:

- The write decision comes from validity, not from the value. `assigned=0`
  is a real setpoint, so `write=true, value=0`.

A4, control disabled, valid offline, `offline_power=3`, `rated=22`:

- The offline arm ignores `control_enabled` and writes `offline_power=3`,
  not `rated=22`. Expected `write=true, value=3`.

A5 and A6 follow the same reading. A5 covers NULL io/piles/write/value,
count 31 (only entries 0-29 cleared, entry 30 untouched), NaN, +inf, -inf
and -1 on each of `assigned_kw`, `rated_kw`, `offline_power_kw`, a bad
field on an offline and on an invalid pile, and `count=0`. A6 runs 10,000
deterministic random cases over 0, 1 and 30 piles, both control modes and
boundary values `{0, -0, 0.001, 0.5, 7, 22, 1e12, 3e38}`. It checks the
spec oracle, `write == valid`, invalid value 0, determinism over two runs,
control flip for the offline arm, outputs outside `count` untouched, and
the pile array byte-identical. The property oracle is the same spec
reading as the module; the independent evidence is the A1-A4 hand vectors
above, which pin every branch of the mapping separately.

## Mutations (A7)

Each mutation was applied to `iems_ev_setpoints.c`, rebuilt, run directly,
then restored with `git checkout --` and rebuilt and rerun green. Logs:
`/tmp/p5-03c-ev-setpoints-verify/mutation-<id>-{build,red,restore-build,green}.log`.

| id | mutation | expected red | observed red | restore |
| --- | --- | --- | --- | --- |
| a | control-off branch writes `assigned` instead of `rated` | A2 | A2 + A6, rc=2, 2 failed | 6/6 pass, rc=0 |
| b | valid offline writes `rated` instead of `offline_power` | A4 | A1, A2, A4 + A6, rc=4, 4 failed | 6/6 pass, rc=0 |
| c | invalid pile is written (`write=true`, value 0) | A1 (ticket A5/A1) | A1, A2 + A6, rc=3, 3 failed | 6/6 pass, rc=0 |
| d | skip the write when online `assigned_kw == 0` | A3 | A3 + A6, rc=2, 2 failed | 6/6 pass, rc=0 |

Raw red excerpts:

```
mutation-a: [  FAILED  ] test_a2_control_disabled_mapping
            A6 property cases=10000 failing_cases=4047 failures=21524
mutation-b: [  FAILED  ] test_a1_control_enabled_mapping
            [  FAILED  ] test_a2_control_disabled_mapping
            [  FAILED  ] test_a4_offline_ignores_control
            A6 property cases=10000 failing_cases=4076 failures=44134
mutation-c: [  FAILED  ] test_a1_control_enabled_mapping
            [  FAILED  ] test_a2_control_disabled_mapping
            A6 property cases=10000 failing_cases=4950 failures=155232
mutation-d: [  FAILED  ] test_a3_zero_assigned_still_writes
            A6 property cases=10000 failing_cases=3054 failures=18915
```

After every restore: `A6 property cases=10000 failing_cases=0 failures=0`
and `[  PASSED  ] 6 test(s).` The final `git status --short` is clean.

## Guards (A8)

All five guards ran at `24234559` with rc=0:

| guard | rc | tail |
| --- | --- | --- |
| `check_no_dynamic_memory.py` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py` | 0 | `No violations.` |
| `check_component_boundary.py` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `guard-<name>.log` in the verify directory.

## Scope and size

Production diff at `24234559`: `iems_ev_setpoints.h` 74 added lines and
`iems_ev_setpoints.c` 53 added lines, 127 total, under the ticket's
150-line expectation. The test is 436 added lines, mostly the 10k property
case and the fixed vectors. The two CMakeLists gain 1 and 3 registration
lines. No other file changes.

## Interpretations and deviations

- `piles == NULL` is BAD_CONFIG even when `count == 0`. The ticket lists
  NULL piles as a bad-config trigger; "count==0 OK" is read as an empty
  run with valid pointers. A test pins both sides.
- On BAD_CONFIG the function clears every non-NULL output array up to
  `min(count, 30)`; the NULL out array that caused the failure is skipped
  because it cannot be written. All non-NULL outputs are deterministically
  zeroed.
- Validation reads all `count` piles, including invalid and offline ones.
  A NaN field on an invalid pile is still BAD_CONFIG, matching the base
  slice convention and the ticket's "any numeric field non-finite".
- No v3 trajectory comparison, no coordinator or app wiring, no device
  write, no full ctest/gates/ASAN run, no push. These are the ticket's
  non-goals.
