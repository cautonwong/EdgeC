# P5-03b c19 verify: EV phase cfg and fail-closed

Unit goal. Make the v3 EV phase keys `PileMinPower`, `PileMaxPower`,
`PileAddThreshold`, `PileReduceThreshold` and `PileCtrlRatio` part of the
typed ems settings, build the complete `ev_phase` in
`iems_strategy_host_cfg_from_ems` with the v3 delay constants, and make host
creation fail closed when EV is enabled but the phase ceiling is not positive.
The v3 site config has no EV keys, so absence means 0 and a disabled EV stays
legal; an enabled EV with `PileMaxPower <= 0` is rejected instead of silently
publishing `has_ev_limit=true` with `ev_limit=0`.

Ticket. `/home/edge/migration/p5-03b-c19-ev-phase-2026-11-29.md`

Baseline `5661d012` (batch 3 integration tip). Worktree
`/tmp/iems-p5-03b-c19-ev-phase/wt`, branch
`worktree-P5-03b-c19-ev-phase`. Not pushed, not merged.
`/home/edge/EdgeC`, other worktrees, `/tmp/iems-integration` and
`/home/edge/test-platform` untouched.

## Commits

- Red `03cad92b`: acceptance tests plus the converter fixture/golden only. The
  three C targets do not compile (`Pile*` fields and the two overload
  constants are absent) and the converter fixture reports `UNKNOWN_KEY` for
  all five keys.
- Green `0ccddd07`: typed five-key EV settings, schema keys, the conditional
  phase build in the mapper, the two overload delay constants, and the host
  positive-ceiling check.
- Test pin `ec7342cc`: extends the A3 host sequence with the v3 second-session
  UP path, so mutation (a) reds A3 as well as A2. Test-only.
- Evidence: this file.

## Decisions

1. `ev_phase` is built only while `PCUEnCtrl == 1`. Ticket rule 2 gives the
   enabled construction; acceptance A5 fixes the observable result as "EV
   off leaves the phase zero, EV enabled builds the complete phase", and
   invariant 3 says a zero phase is legal while EV is off. Building the
   delays unconditionally would contradict A5 and change the existing
   EV-off assertions in `expect_zero_host_extras` and the A6 property.
2. `PileCtrlRatio` is passed through unchanged in both phase configs. v3
   clamps `(0,1]` in the engine (v3:643-648), so the mapper does not copy the
   clamp; the engine stays the single clamp point.
3. No loader or schema semantic range is added for the five keys (ticket rule
   1). The host enforces the meaning at create time: finite, `min >= 0`,
   `max >= min`, and `max > 0` while enabled. A negative `PileMinPower` is
   therefore rejected with `"ev_phase"` while EV is enabled and ignored while
   disabled, matching the zero-phase rule.
4. The ticket predicted mutation (a) would red A2 and A3. The listed A3
   sequence is DOWN-only, so the first mutation run left A3 green. Commit
   `ec7342cc` adds the v3 second-session UP path with an independently
   derived 23 kW target; the mutation now reds both.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1, data shape | `iems_ems_ev_t` adds four `int32_t` and one `double`; `IEMS_EMS_SETTINGS_SCALAR_KEYS` 36 -> 41 |
| Rule 1, loader | `k_ems_keys` gains the five names; four use `EMS_EV_INT`, ratio uses `EMS_EV_DOUBLE`; absent keys keep the zeroed struct |
| Rule 1, schema | `config/schema/ems.schema.json` adds four `integer` and one `number` property, no semantic bounds |
| Rule 2, complete phase | One conditional block in `iems_strategy_host_cfg.c` assigns trigger, active and both overload delays from the five keys plus `ExpansionStart` |
| Rule 2, named delays | `IEMS_EV_TRIGGER_DEFAULT_DELAY_MS` 2000, `IEMS_EV_ACTIVE_DEFAULT_*` 8000/60000/10000/10000, new `IEMS_EV_OVERLOAD_ENTER_MS` 3000 and `IEMS_EV_OVERLOAD_RECOVER_MS` 5000 |
| Rule 2, ratio | Copied to `trigger_cfg.ratio` and `active_cfg.ratio` without a clamp |
| Rule 3, fail closed | `validate_ev_phase` returns `"ev_phase"` when an enabled EV has `trigger.max_limit_kw <= 0` or `active.max_limit_kw <= 0`; the existing `max < min` and finite checks stay |
| Rule 4, pure | The mapper still does no IO, clock read, global write or allocation; the host guard only reads |
| Rule 5, engine untouched | No change to `iems_ev_phase.c`, `iems_ev_trigger.c`, `iems_ev_active.c` or `iems_ev_overload.c`; only the two new constants in `iems_ev_overload.h` |
| A1 | Loader defaults/explicit tests extended; new `config_convert_ev_phase_src` fixture and `golden/ems_ev_phase` pair; existing ems golden untouched |
| A5 | `test_a4_ev_mapping`, the A9 property and the A2/A3 tests assert zero phase while EV is off and the full field set while enabled |
| A6 | Four mutations, each red and restored, logs under `/tmp/p5-03b-c19-ev-phase-verify/mutation-*.log` |

## Commands

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_pcs_settings test_iems_strategy_host_cfg test_iems_strategy_host -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pcs_settings|test_iems_strategy_host_cfg|test_iems_strategy_host' --output-on-failure
python3 tests/test_config_convert.py
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
python3 ci/scripts/check_open_closed_plugins.py --root .
python3 ci/scripts/check_single_responsibility.py --root .
python3 ci/scripts/check_composition_root_budget.py --root .
```

Logs are under `/tmp/p5-03b-c19-ev-phase-verify/`; the red build is
`/tmp/p5-03b-c19-red-build.log`. The red converter run is
`/tmp/p5-03b-c19-red-convert.log`.

## Red evidence (`03cad92b`)

```
tests/test_iems_pcs_settings.c:30:1: error: static assertion failed: "ems schema has 41 retained scalar keys"
tests/test_iems_strategy_host.c:106:37: error: 'IEMS_EV_OVERLOAD_ENTER_MS' undeclared
tests/test_iems_strategy_host_cfg.c:473:57: error: 'iems_ems_ev_t' has no member named 'PileMinPower'
tests/test_iems_strategy_host_cfg.c:474:57: error: 'iems_ems_ev_t' has no member named 'PileMaxPower'
```

```
$ python3 tests/test_config_convert.py TestConfigConvert.test_ev_phase_ems_keys_convert_to_golden
FAIL ems_cfg.json: UNKNOWN_KEY PileAddThreshold
FAIL ems_cfg.json: UNKNOWN_KEY PileCtrlRatio
FAIL ems_cfg.json: UNKNOWN_KEY PileMaxPower
FAIL ems_cfg.json: UNKNOWN_KEY PileMinPower
FAIL ems_cfg.json: UNKNOWN_KEY PileReduceThreshold
RESULT FAIL: ems conversion rejected
```

## Green evidence (`0ccddd07` + `ec7342cc`)

```
$ ctest -R 'test_iems_pcs_settings|test_iems_strategy_host_cfg|test_iems_strategy_host'
1/3 Test #173: test_iems_strategy_host ..........   Passed    0.00 sec
2/3 Test #174: test_iems_strategy_host_cfg ......   Passed    0.01 sec
3/3 Test #287: test_iems_pcs_settings ...........   Passed    0.20 sec
100% tests passed, 0 tests failed out of 3
```

Per binary:

| Target | Tests |
| --- | --- |
| `test_iems_pcs_settings` | 16 passed |
| `test_iems_strategy_host_cfg` | 14 passed |
| `test_iems_strategy_host` | 8 passed |
| `test_config_convert.py` | 25 passed |

Loader output:

```
A1 defaults: pf={0,0,0.970000,0.020000,5.000000,2,2,3} ev={0,0,0,0.000000,0,0,0,0,0.000000}
A2 explicit: pf={1,2,0.900000,0.050000,6.000000,5,0,4} ev={1,10,5,20.000000,2,10,3,7,0.500000}
```

Mapper golden output:

```
A2 phase: trigger={2.000,10.000,1.000,2000} active={2.000,10.000,3.000,7.000,1.000,5.000,8000,60000,10000,10000} overload={3000,5000}
A2 ratio pass-through: trigger=0.500000 active=0.500000
```

Host tick output:

```
A3 create: host=set error=none
A3 t=1000 p_ev=0 grid=5 target=2.0 has=1
A3 t=1500 p_ev=3 grid=5 target=0.0 has=1
A3 t=3500 p_ev=3 grid=5 target=5.0 has=1
A3 t=3600 p_ev=3 grid=5 target=5.0 has=1
A3 t=63600 p_ev=3 grid=5 target=8.0 has=1
A3 t=63700 p_ev=0 grid=5 target=8.0 has=1
A3 t=73700 p_ev=0 grid=5 target=2.0 has=1
A3 t=74000 p_ev=3 grid=5 target=0.0 has=1
A3 t=76000 p_ev=3 grid=5 target=5.0 has=1
A3 t=77000 p_ev=18 grid=5 target=5.0 has=1
A3 t=85000 p_ev=18 grid=5 target=23.0 has=1
```

Fail-closed and disabled output:

```
A4 max=0 min=0 -> host=NULL error=ev_phase
A4 max=2 min=5 -> host=NULL error=ev_phase
A4 ev off + zero phase -> host=set error=none
A4 ev_cp_max=0 -> host=NULL error=ev_cp_max
```

Converter fixture self-check (`_convert_case.json`):

```
file ems_cfg.json: kept=5 dropped=0 deprecated=0 ignored=0 secret_replaced=0 secret_unset=0 unknown=0 -> OK
== check ems against .../tools/migration/golden/ems_ev_phase
OK ems_cfg.json: bytes match
RESULT CHECK OK: 1 file(s)
```

## A1-A3 independent hand calculations

A1 loader. A bare `schema_version` document leaves all five keys 0; the
explicit document carries `2/10/3/7/0.5`. The values are the ticket's explicit
example plus a non-1 ratio, not a read of the new struct.

A2 phase golden. Input `PCUEnCtrl=1, MaxLoadLimit=10, ExpansionStart=5,
PCUPowerLimit=20, PileMinPower=2, PileMaxPower=10, PileAddThreshold=3,
PileReduceThreshold=7, PileCtrlRatio=1.0`. Derivation: trigger and active both
take min 2 and max 10; active takes add 3, reduce 7, expansion 5; ratio 1.0.
The delays are the v3 hard-coded elapsed times: trigger 2000 (v3:670, header
`iems_ev_trigger.h:50`), UP 8000 (v3:736), DOWN 60000 (v3:760), STABLE 10000
(v3:774), EXIT 10000 (v3:791), overload enter 3000 and recover 5000 (v3:583-
606). Expected `trigger {2,10,1.0,2000}`, `active
{2,10,3,7,1.0,5,8000,60000,10000,10000}`, `overload {3000,5000}`; observed
exactly that. With ratio 0.5 the two ratio fields become 0.5.

A3 host ticks. Threshold is `MaxLoadLimit` 10, `cp_max` is `PCUPowerLimit` 20,
grid is 5 in every tick:

| t | p_ev | Derivation | Expected | Observed |
| --- | --- | --- | --- | --- |
| 1000 | 0 | cp < 1 -> IDLE, target min 2 | 2 | 2 |
| 1500 | 3 | cp >= 1 latches the trigger at 1500, WAITING target 0 | 0 | 0 |
| 3500 | 3 | 3500-1500 = 2000 >= 2000; floor((10-5)*1) = 5, cap 10 | 5 | 5 |
| 3600 | 3 | p_diff = 20-3 = 17 > reduce 7; DOWN latches, target keeps 5 | 5 | 5 |
| 63600 | 3 | 63600-3600 = 60000; mid=(3+7)/2=5; max(3+5,2)=8 | 8 | 8 |
| 63700 | 0 | cp <= 1 latches EXIT at 63700; DOWN re-latches, target keeps 8 | 8 | 8 |
| 73700 | 0 | 73700-63700 = 10000 >= 10000; EXIT target min 2 | 2 | 2 |
| 74000 | 3 | new session; cp >= 1 latches, WAITING target 0 | 0 | 0 |
| 76000 | 3 | 2000 ms reached; floor((10-5)*1) = 5 | 5 | 5 |
| 77000 | 18 | p_diff = 20-18 = 2 < add 3; UP latches, target keeps 5 | 5 | 5 |
| 85000 | 18 | 8000 ms reached; adjust 5, target = 18+5 = 23 (cap on adjust, not target) | 23 | 23 |

## Mutation table

Each mutation was applied on top of `ec7342cc`, built, run, and restored with
`git checkout -- <file>`; every restore rebuilt and passed 14/14
`test_iems_strategy_host_cfg`. Logs are
`/tmp/p5-03b-c19-ev-phase-verify/mutation-{a,b,c,d}.log`.

| ID | Mutation | Expected red | Observed red | Restored |
| --- | --- | --- | --- | --- |
| a | Delete `.up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS` | A2 and A3 | `test_a10_ev_phase_golden` (up_delay 0 != 8000), `test_a11_ev_phase_host_ticks` (t=77000 target 23 != 5), plus `test_a4_ev_mapping` and `test_a9_pf_ev_property_10k`; `test_a5b` fails on the leaked singleton (`owner`) after a11 aborts | green |
| b | Delete the positive-ceiling check in `validate_ev_phase` | A4 | `test_a5b_ev_phase_fail_closed`: `A4 max=0 min=0 -> host=set error=none`; the only failure | green |
| c | Write `PileMinPower` into both `max_limit_kw` fields | A3 | A3 t=3500 target 2 != 5; also A2 (`{2,2,...}`), A4, A5b and A9 fail | green |
| d | Hard-code `ratio = 1.0` in both configs | A2 with a non-1 ratio | A2 ratio pass-through prints 1.0 for a 0.5 input; A9 also fails | green |

Mutation a's A5b row is a cascade, not an independent signal: the failing A3
test longjmps before `iems_strategy_host_destroy`, so the process singleton
owner stays set and the next create sees `"owner"` first. The restored run is
clean. The gcov "overwriting an existing profile data with a different
timestamp" line on restore rebuilds is a coverage-data artifact, not a test
failure.

## Guard results

| Guard | rc |
| --- | --- |
| check_no_dynamic_memory | 0 |
| check_stack_usage | 0 |
| check_alloc_null | 0 |
| check_component_boundary | 0 |
| check_plane_isolation | 0 |
| check_open_closed_plugins | 0 |
| check_single_responsibility | 0 |
| check_composition_root_budget | 0 |
| check_public_structs (adjacent) | 0 |
| check_caller_allocated_storage (adjacent) | 0 |
| check_doc_references (adjacent) | 0 |

## Diff

```
 cmd/iems/iems_ev_overload.h                        |   4 +
 cmd/iems/iems_pcs_settings.c                       |   9 +-
 cmd/iems/iems_pcs_settings.h                       |  19 +-
 cmd/iems/iems_strategy_host.c                      |   3 +
 cmd/iems/iems_strategy_host_cfg.c                  |  28 ++
 cmd/iems/iems_strategy_host_cfg.h                  |   9 +-
 config/schema/ems.schema.json                      |  15 +
 tests/guards/fixtures/config_convert_ev_phase_src/_convert_case.json | 6 +
 tests/guards/fixtures/config_convert_ev_phase_src/ems_cfg.json       | 7 +
 tests/test_config_convert.py                       |  30 ++
 tests/test_iems_pcs_settings.c                     |  38 ++-
 tests/test_iems_strategy_host.c                    |   4 +-
 tests/test_iems_strategy_host_cfg.c                | 327 ++++++++++++++++++++-
 tools/migration/golden/ems_ev_phase/ems_cfg.json   |   8 +
 14 files changed, 478 insertions(+), 29 deletions(-)
```

The 327-line test delta is three new tests (`test_a10_ev_phase_golden`,
`test_a11_ev_phase_host_ticks`, `test_a5b_ev_phase_fail_closed`, the
`expect_enabled_ev_phase`/`expect_ev_phase` helpers) plus the A4/A5/A9
conditional phase assertions. Production is 77 insertions and 10 deletions
across the six C files plus the schema, comments included.

## Residuals

1. No producer, hub or runtime IO is wired (ticket non-goal). `p_ev_kw` still
   comes from `iems_strategy_host_tick_t`; the app supplies 0 until c19p1/p2
   land, so the mapped phase is exercised through the host tick tests only.
2. A disabled EV ignores any `Pile*` values, including an inverted pair,
   because the mapper leaves the phase zero and the host skips its validation
   while disabled. This is the ticket's "EV off may be all zero" rule; the
   values become meaningful only when `PCUEnCtrl=1`.
3. `PileCtrlRatio` has no load-time range. The loader only rejects a
   non-finite number; the EV engine clamps `(0,1]` as before. A negative or
   above-1 ratio is accepted at load and clamped at evaluation.
4. The host output exposes only `ev_limit_kw`/`has_ev_limit`; A3 therefore
   asserts the limit values and not the internal `INACTIVE/ACTIVE/WAITING`
   reason. Phase and reason composition stay covered by the existing
   `test_iems_ev_phase`/`test_iems_ev_chain` suites, which are unchanged.
5. Only the three focused C targets, the config-convert suite, the eight
   required guards and three adjacent guards were run. Full ctest, the ASAN
   matrix and the architecture gates are the main thread's post-merge
   battery, per the ticket.
6. Capacity is untouched: `IEMS_EV_MAX_PILES` stays 31 (c21), no hub or pile
   allocation change.
