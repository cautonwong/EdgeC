# P5-03b c14 verify: SOC global bounds wiring

Unit goal. Wire the already-modeled `SOCmax`/`SOCmin` keys of `ems_cfg.json`
into the coordinator global SOC bounds with v3 semantics: an absent key keeps
the coordinator's current direction, a present key (including 0) overwrites
only that direction, and `iems_coordinator_set_soc_bounds` stays the only
validator. No schema, converter, power-envelope, observe, PF/EV or tag change.

Ticket. `/home/edge/migration/p5-03b-c14-soc-bounds-2026-11-29.md`

Baseline `98da2bdc` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c14-soc-bounds/wt`, branch
`worktree-P5-03b-c14-soc-bounds`. Not pushed, not merged.
`/home/edge/EdgeC`, `/home/edge/test-platform` and `/tmp/iems-integration/wt`
untouched.

## Commits

- Red `77b67c36`: presence, getter and app-wiring tests only. The production
  side is absent, so all three focused targets fail to compile.
- Green `be3afe7b`: presence flags in the typed settings and loader, the
  coordinator getter, the apply function in the EMS-to-coordinator mapping
  module, the thin boot call, and the composition-root ledger entry.
- This evidence file is the third commit on the branch.

## Design placement

The directive for this slice was design first, with no baseline growth beyond
irreducible wiring. The logic is placed by ownership, not by the shortest
path to a green test.

| Concern | Owner | Why |
| --- | --- | --- |
| Presence flags | `iems_ems_settings_t` + loader | 0 is a legal SOC value, so absence cannot be a sentinel |
| Read side | `iems_coordinator_get_soc_bounds` | The coordinator struct stays opaque to the app |
| Apply rule | `iems_coordinator_apply_soc_bounds` in `iems_coordinator_settings.c` | This module already owns typed EMS settings to coordinator state; the coordinator itself stays free of config DTOs |
| Boot call + fail-closed | `_load_startup_configs` in `iems_app.c` | Composition root decides startup policy and logging context |
| Validation | `iems_coordinator_set_soc_bounds` | One validation point, unchanged |

`iems_app.c` grew exactly 7 lines, all irreducible wiring:

1. `#include "iems_coordinator_settings.h"` (declaration visibility).
2. `char soc_err[256];` (failure reason buffer).
3. `if (iems_coordinator_apply_soc_bounds(...,` (call).
4. `&app->pcs_settings, soc_err, sizeof(soc_err)) != 0) {` (call continuation).
5. `LOG_ERROR(..., "IEMS soc bounds apply failed: %s; boot aborted", soc_err);`
   (the ticket's one ERROR line).
6. `return -1;` (boot abort).
7. `}`.

`ci/baseline/composition_root_budget.txt` records `cmd/iems/iems_app.c|799`
(792 -> 799) with the same line-by-line reason. `assemble` itself is untouched
at 200 lines; the SRP guard stays green.

## Change files

```
$ git diff --stat 98da2bdc..be3afe7b
 ci/baseline/composition_root_budget.txt |   5 +-
 cmd/iems/iems_app.c                     |   7 ++
 cmd/iems/iems_coordinator_settings.c    |  31 ++++++++
 cmd/iems/iems_coordinator_settings.h    |  27 ++++++-
 cmd/iems/iems_microgrid_coordinator.c   |   8 ++
 cmd/iems/iems_microgrid_coordinator.h   |   7 ++
 cmd/iems/iems_pcs_settings.c            |   3 +
 cmd/iems/iems_pcs_settings.h            |   8 ++
 tests/test_iems_app_observe_app.c       | 137 +++++++++++++++++++++++++++++++-
 tests/test_iems_coordinator_settings.c  | 137 ++++++++++++++++++++++++++++++++
 tests/test_iems_pcs_settings.c          |  52 ++++++++++++
 11 files changed, 419 insertions(+), 3 deletions(-)
```

The schema, converter, goldens, observe, PF/EV and tag catalog files are not in
the diff.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1 presence shape | `bool SOCmax_present; bool SOCmin_present;` next to the two values in `iems_ems_settings_t`; the header states 0 is legal and the loader sets the flags |
| Rule 1 loader | `cJSON_GetObjectItemCaseSensitive(root, "SOCmax"/"SOCmin") != NULL`, nothing else changes in parsing or error semantics |
| Rule 1 getter | `iems_coordinator_get_soc_bounds(const coord *, double *min, double *max)`, -1 and no writes on any NULL |
| Rule 2 app wiring | `_load_startup_configs` calls `iems_coordinator_apply_soc_bounds` right after the PCS settings load, before the LC user-cfg load and observe assembly |
| Rule 2 absent ems or both keys absent | apply returns 0 without reading or calling the setter |
| Rule 2 one or both present | getter snapshot, replace only present directions, one setter call |
| Rule 2 no copied bounds | the app and the apply function never range-check; only the setter does |
| Rule 3 loader scope | presence only; values, types and failure semantics unchanged |
| Rule 4 purity | getter is read-only; the only write is the boot-time setter call; no clock, IO or globals |
| Rule 5 failure atomicity | the setter writes after all checks; the app refuses boot on -1 and destroys the aggregate |
| Invariant absent keeps current | apply tests A2/A3/A4 and app tests A2/A3/A4 |
| Invariant present including 0 overwrites | loader A5 plus app A5 (`SOCmin=0` gives 0/100) |
| Invariant both keys one call | apply A1 and app A1 |
| Invariant illegal pair changes nothing | apply A6 with getter snapshots before and after |
| Invariant ems absent does not wire | apply case `ems=0` and app A7 |
| Invariant getter/setter round trip | `test_get_soc_bounds` |
| Observability | one INFO per applied pair (`iems_coordinator_settings.c`), one ERROR and boot abort on rejection (`iems_app.c`) |

## Commands

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_pcs_settings test_iems_coordinator_settings test_iems_app_observe_app -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pcs_settings|test_iems_coordinator_settings|test_iems_app_observe_app' --output-on-failure
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
python3 ci/scripts/check_open_closed_plugins.py --root .
python3 ci/scripts/check_single_responsibility.py --root .
python3 ci/scripts/check_composition_root_budget.py --root .
```

Logs are under `/tmp/p5-03b-c14-soc-bounds-verify/`. The red log is
`red-build.log`, the green run is `ctest-green-3.log`, the per-binary output is
`final-*.out`, and the guard logs are `guard-*.log`.

## Red evidence (`77b67c36`)

```
$ cmake --build build --target test_iems_pcs_settings test_iems_coordinator_settings test_iems_app_observe_app
tests/test_iems_coordinator_settings.c:369:22: error: implicit declaration of function 'iems_coordinator_get_soc_bounds'; did you mean 'iems_coordinator_set_soc_bounds'?
tests/test_iems_coordinator_settings.c:398:10: error: 'iems_ems_settings_t' has no member named 'SOCmin_present'
tests/test_iems_coordinator_settings.c:434:26: error: implicit declaration of function 'iems_coordinator_apply_soc_bounds'
tests/test_iems_pcs_settings.c:157:22: error: 'iems_ems_settings_t' has no member named 'SOCmax_present'
tests/test_iems_app_observe_app.c:138:22: error: implicit declaration of function 'iems_coordinator_get_soc_bounds'
rc=1
```

The mutation table below carries the behavior-level red. It runs the same tests
against four broken implementations and names the failing test for each.

## Green evidence (`be3afe7b`)

```
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pcs_settings|test_iems_coordinator_settings|test_iems_app_observe_app' --output-on-failure
1/3 Test #136: test_iems_coordinator_settings ...   Passed
2/3 Test #178: test_iems_app_observe_app .......   Passed
3/3 Test #286: test_iems_pcs_settings ..........   Passed
100% tests passed, 0 tests failed out of 3
```

Per binary: `test_iems_coordinator_settings` 11 passed,
`test_iems_app_observe_app` 10 passed, `test_iems_pcs_settings` 15 passed.

Coordinator and apply output:

```
c14 getter: default 10/95, null args rejected, round-trip 20/80 and 0/100
[INFO][CORE] IEMS soc bounds: applied SOCmin=20.0 SOCmax=80.0
c14 apply[0] ems=1 present={1:20,1:80} -> 20.0/80.0
c14 apply[1] ems=1 present={0:0,0:0} -> 10.0/95.0
[INFO][CORE] IEMS soc bounds: applied SOCmin=5.0 SOCmax=95.0
c14 apply[2] ems=1 present={1:5,0:0} -> 5.0/95.0
[INFO][CORE] IEMS soc bounds: applied SOCmin=10.0 SOCmax=90.0
c14 apply[3] ems=1 present={0:0,1:90} -> 10.0/90.0
[INFO][CORE] IEMS soc bounds: applied SOCmin=0.0 SOCmax=100.0
c14 apply[4] ems=1 present={1:0,1:100} -> 0.0/100.0
c14 apply[5] ems=0 present={1:1,1:99} -> 10.0/95.0
c14 A6 reject[0] min=1/90 max=1/10 -> set_soc_bounds rejected min=90.0 max=10.0 (bounds 10.0/95.0 -> 10.0/95.0)
c14 A6 reject[1] min=1/-1 max=0/0 -> set_soc_bounds rejected min=-1.0 max=95.0 (bounds 10.0/95.0 -> 10.0/95.0)
c14 A6 reject[2] min=0/0 max=1/101 -> set_soc_bounds rejected min=10.0 max=101.0 (bounds 10.0/95.0 -> 10.0/95.0)
[  PASSED  ] 11 test(s).
```

Loader presence output:

```
c14 presence absent: min=0/0 max=0/0
c14 presence min0: min=0/1 max=0/0
c14 presence max100: min=0/0 max=100/1
c14 presence both: min=20/1 max=80/1
[  PASSED  ] 15 test(s).
```

App boot output:

```
c14 app bounds min=10.0 max=90.0 (want 10.0/90.0)     # A8 golden, 10/95 -> 10/90
A9 ems absent: boot OK, observe getter NULL, bounds 10/95
c14 app bounds min=20.0 max=80.0 (want 20.0/80.0)     # A1
c14 app bounds min=10.0 max=95.0 (want 10.0/95.0)     # A2
c14 app bounds min=5.0 max=95.0 (want 5.0/95.0)       # A3
c14 app bounds min=10.0 max=90.0 (want 10.0/90.0)     # A4
c14 app bounds min=0.0 max=100.0 (want 0.0/100.0)     # A5
[ERROR][CORE] IEMS soc bounds apply failed: set_soc_bounds rejected min=90.0 max=10.0; boot aborted
c14 A6 invalid[0]: assemble NULL
[ERROR][CORE] IEMS soc bounds apply failed: set_soc_bounds rejected min=-1.0 max=95.0; boot aborted
c14 A6 invalid[1]: assemble NULL
[ERROR][CORE] IEMS soc bounds apply failed: set_soc_bounds rejected min=10.0 max=101.0; boot aborted
c14 A6 invalid[2]: assemble NULL
[  PASSED  ] 10 test(s).
```

## A1-A7 independent hand calculations

| Case | Loaded ems | Presence (min,max) | Current | New pair | Setter | Expected getter |
| --- | --- | --- | --- | --- | --- | --- |
| A1 | `SOCmax=80, SOCmin=20` | (true,true) | 10/95 | 20/80 | 20>=0, 80<=100, 20<80, finite: write | 20/80 |
| A2 | `schema_version` only | (false,false) | 10/95 | no call | not reached | 10/95 |
| A3 | `SOCmin=5` | (true,false) | 10/95 | 5/95 | 5>=0, 95<=100, 5<95: write | 5/95 |
| A4 | `SOCmax=90` | (false,true) | 10/95 | 10/90 | 10>=0, 90<=100, 10<90: write | 10/90 |
| A5 | `SOCmin=0, SOCmax=100` | (true,true) | 10/95 | 0/100 | 0>=0, 100<=100, 0<100: write | 0/100 |
| A6a | `SOCmin=90, SOCmax=10` | (true,true) | 10/95 | 90/10 | min>=max: -1, no write | 10/95 |
| A6b | `SOCmin=-1` | (true,false) | 10/95 | -1/95 | min<0: -1, no write | 10/95 |
| A6c | `SOCmax=101` | (false,true) | 10/95 | 10/101 | max>100: -1, no write | 10/95 |
| A7 | no ems file | file absent | 10/95 | no call | not reached | 10/95 |

A5 is the 0-is-not-absent proof. If presence were inferred from a non-zero
value, the min direction would keep 10 and the result would be 10/100.

A8, the behavior change. The golden `tools/migration/golden/ems/ems_cfg.json`
carries `SOCmax=90, SOCmin=10`. Before this slice the app left the coordinator
at its 10/95 defaults. After boot wiring the same app test observes 10/90. This
is the intended change; no other app test pinned the old pair.

A9. All eight guards pass. `assemble` remains at 200 lines. The composition
root ledger moved 792 -> 799 for the 7 irreducible lines above.

## A10 mutation table

Each mutation was applied on top of `be3afe7b`, built, run against the same
three targets, then restored with `git checkout --` and rerun green.

| ID | Mutation | Expected red | Observed red | Restored |
| --- | --- | --- | --- | --- |
| a | Drop the both-absent no-op and use `SOCmin`/`SOCmax` unconditionally, so an absent key writes 0 | A2 loader/app and single-direction cases | `-1 != 0` in `test_apply_soc_bounds_present_directions`; app `test_c14_app_absent_keys_keep_defaults`, `test_c14_app_only_min`, `test_c14_app_only_max`, `test_c14_app_explicit_zero` fail | green |
| b | Use `SOCmax` for both directions | A3/A4 | `-1 != 0` in `test_apply_soc_bounds_present_directions`; `0 != -1` in `test_apply_soc_bounds_rejects_invalid`; app A8 and `test_c14_app_both_keys` fail | green |
| c | Loader sets both presence flags to true | A2 | `test_soc_key_presence` fails; app A2/A3/A4/A5 fail | green |
| d | Ignore the setter result and always return 0 | A6 | `0 != -1` in `test_apply_soc_bounds_rejects_invalid`; `test_c14_app_invalid_bounds_refuse_boot` sees a non-NULL app | green |

Logs: `mutation-a.log`, `mutation-b.log`, `mutation-c.log`, `mutation-d.log`,
with the matching `mutation-*-restored.log` showing
`100% tests passed, 0 tests failed out of 3`.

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

## Residuals

1. App A6 proves boot refusal. The "no partial bounds change" half is proven at
   the coordinator level with getter snapshots before and after the rejected
   apply, because a refused boot destroys the coordinator that would hold the
   fields.
2. The loader still accepts any int32 `SOCmax`/`SOCmin` on purpose. Out-of-range
   values fail closed at boot through the setter; the app and mapper never
   duplicate the range check.
3. Only the three focused targets, the eight guards and the four mutations were
   run. Full ctest, architecture gates, fanalyzer and ASAN are the main
   thread's post-merge battery, per the ticket.
4. The apply INFO is logged by the mapping module and the rejection ERROR by
   the composition root. This splits logging by layer: the module reports what
   it wrote, the root reports that boot aborted and carries the reason.
5. The app tests live in `test_iems_app_observe_app.c` to reuse the ticket's
   acceptance target. The file now covers the c10 observe sentinel and the c14
   boot wiring.
6. Bounds are applied once at boot. There is no runtime reconfiguration, no new
   clock, tag or IO, and the getter/setter pair keeps the coordinator opaque.
7. Per-slot `SOCUpperLimit`/`SOCLowerLimit` and the power-envelope keys remain
   out of scope, as the ticket lists them as non-goals.
