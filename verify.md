# P5-03d-c2 verify evidence

Unit: per-file presence on the typed PCS settings loader + typed adapter into
`iems_strategy_priority_resolve_lc`.
Ticket (five-column spec / contract): `/home/edge/migration/p5-03d-c2-priority-loader-adapter-2026-11-27.md`.
Worktree: `/tmp/iems-p5-03d-c2/wt`; branch `worktree-P5-03d-c2`; base `feat/iems 58c2998b`.
Red SHA: `8649e066`. Green SHA: `b4480c22`.

Logs: `/tmp/p5-03d-c2-verify/` (configure.log, red.log, green.log,
green-*-direct.log, mutation-*.log, final-*.log, guard-*.log).
This file is untracked at the worktree root; it is evidence, not a code change.

## Expected-value derivation (independent of the implementation)

Source: the ticket's five columns and `docs/design/strategy-classification.md`
§6/§6.1, both written before this code.

| Rule (spec) | Consequence used as expectation |
| --- | --- |
| per-LC: override > base > ABSENT (§6, 业务规则 2) | override 60 and base 80 both present: result value is 60, source `LC_OVERRIDE` |
| both present and different: `conflict=true`, high wins, never averaged (§6) | the 60/80 case also yields `conflict=true`; 80/80 yields `conflict=false` |
| 0 is a legal configured value, not ABSENT (业务规则 3) | override 0 + base 80: `OK`, value 0, source `LC_OVERRIDE`, `conflict=true` |
| ABSENT is only the return code; `source` says which side supplied (§6) | no override + base 80: `OK`, value 80, source `LC_BASE`; both absent: `ABSENT` with `{0, ABSENT, false, false}` |
| presence and value come from the same settings (数据形状, 不变量) | `lc_present=false` with a zeroed `lc` and no override: `ABSENT`, never `LC_BASE 0` |
| override entry mapping: type 0 -> int, type 1 -> double; other types are BAD_INPUT (业务规则 2) | type 2 entry: `BAD_INPUT`; non-finite double: `BAD_INPUT`; `out` reset |
| `deprecated_used` is always false for the LC resolver (§6, 不变量) | asserted false on every successful LC case |
| golden `lc_devs/LC1..LC5` PowerLimit is type 1 / 80; golden `lc/lc_cfg.json` PowerLimit is int 80 | all five resolve to `OK`, value 80, source `LC_OVERRIDE`, `conflict=false` |

The verifier can re-derive the load-bearing case independently: override 60
(type 0 int) vs base 80 -> higher priority override supplies 60, values differ
so `conflict=true`, return code `OK`, `deprecated_used=false`.

## Commands (run inside `/tmp/iems-p5-03d-c2/wt`)

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_strategy_priority_cfg test_iems_strategy_priority test_iems_pcs_settings -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_priority_cfg|test_iems_strategy_priority|test_iems_pcs_settings' --output-on-failure
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

Build used `-j2` per the night-batch rule. Configure rc=0; all builds rc=0.
No compiler warning came from the changed files (the only warning in the build
log is the pre-existing third-party `open62541` one).

## Red (SHA 8649e066)

`red.log`: focused ctest rc=8, `33% tests passed, 2 tests failed out of 3`;
`test_iems_strategy_priority` passed (resolver unchanged), failures were:

```
138 - test_iems_strategy_priority_cfg (Failed)   7 of 9 cases:
  test_golden_override_matches_base
  test_override_beats_base_conflict
  test_equal_override_and_base_no_conflict
  test_base_only_when_override_missing
  test_override_zero_is_a_value
  test_settings_null_uses_override
  test_bad_input
242 - test_iems_pcs_settings (Failed)            1 of 10 cases:
  test_presence_tracks_each_file
```

Sample red line (`red.log`), stub always returning ABSENT:

```
[prio-cfg] override 60 vs base 80  override=type0 int 60 base=80 -> rc=ABSENT value=0 source=ABSENT deprecated_used=0 conflict=0
```

The two adapter cases that passed in red are the both-absent paths
(`test_both_absent`, `test_lc_present_false_never_yields_base_zero`), where the
stub's ABSENT answer happens to match. The failing set still covers A2-A6.

## Green (SHA b4480c22)

`final-ctest.log`: rc=0, `100% tests passed, 0 tests failed out of 3`.
Direct binary logs (input and result printed per case):

```
test_iems_strategy_priority_cfg  9 test(s), PASSED 9
test_iems_strategy_priority     17 test(s), PASSED 17
test_iems_pcs_settings          10 test(s), PASSED 10
```

Representative green lines (`green-cfg-direct.log`):

```
[prio-cfg] LC1                       override=type1 double 80 base=80 -> rc=OK value=80 source=LC_OVERRIDE deprecated_used=0 conflict=0
[prio-cfg] override 60 vs base 80    override=type0 int 60 base=80 -> rc=OK value=60 source=LC_OVERRIDE deprecated_used=0 conflict=1
[prio-cfg] override 80 vs base 80    override=type1 double 80 base=80 -> rc=OK value=80 source=LC_OVERRIDE deprecated_used=0 conflict=0
[prio-cfg] NULL override, base 80    override=ABSENT base=80 -> rc=OK value=80 source=LC_BASE deprecated_used=0 conflict=0
[prio-cfg] both absent               override=ABSENT base=ABSENT -> rc=ABSENT value=0 source=ABSENT deprecated_used=0 conflict=0
[prio-cfg] override 0 vs base 80     override=type0 int 0 base=80 -> rc=OK value=0 source=LC_OVERRIDE deprecated_used=0 conflict=1
[prio-cfg] override 0, no base       override=type1 double 0 base=ABSENT -> rc=OK value=0 source=LC_OVERRIDE deprecated_used=0 conflict=0
[prio-cfg] override 60, NULL settings override=type1 double 60 base=ABSENT -> rc=OK value=60 source=LC_OVERRIDE deprecated_used=0 conflict=0
[prio-cfg] lc_present=0, lc zero     override=ABSENT base=ABSENT -> rc=ABSENT value=0 source=ABSENT deprecated_used=0 conflict=0
[prio-cfg] entry type 2              override=type2 invalid base=80 -> rc=BAD_INPUT value=0 source=ABSENT deprecated_used=0 conflict=0
[prio-cfg] override NaN              override=type1 double nan base=80 -> rc=BAD_INPUT value=0 source=ABSENT deprecated_used=0 conflict=0
```

`green-pcs-direct.log`: `test_presence_tracks_each_file` OK; 10/10 pass
(both-absent double false, ems-only, lc-only, golden both true, `loaded`
unchanged).

## Mutation table (A7)

Each mutant was applied on top of green, built, run, then restored with
`git checkout --` and rebuilt green. Logs in `/tmp/p5-03d-c2-verify/`.

| Mutant | Change | Red evidence | Restored |
| --- | --- | --- | --- |
| A | override value 0 treated as absent (`*override_key == 0` -> NULL) | `mutation-a-zero-as-absent.log` rc=1, 1 failed: `test_override_zero_is_a_value`; observed `override 0 vs base 80 -> rc=OK value=80 source=LC_BASE conflict=0` | `mutation-a-restored.log` rc=0, 9/9 |
| B | swap precedence (base passed as the high key) | `mutation-b-base-wins.log` rc=4, 4 failed: `test_override_beats_base_conflict`, `test_base_only_when_override_missing`, `test_override_zero_is_a_value`, `test_settings_null_uses_override`; observed `override 60 vs base 80 -> value=80 source=LC_OVERRIDE` | `mutation-b-restored.log` rc=0, 9/9 |
| C | average on conflict | `mutation-c-averaged.log` rc=2, 2 failed: `test_override_beats_base_conflict` (observed value 70), `test_override_zero_is_a_value` (observed value 40) | `mutation-c-restored.log` rc=0, 9/9 |

## Guards (final tree)

All five ticket guards rc=0 on the final tree (`final-guard-*.log`):
`check_no_dynamic_memory`, `check_stack_usage`, `check_alloc_null`,
`check_component_boundary`, `check_plane_isolation`.

## Deviations

1. The red commit declares `ems_present/lc_present` on `iems_pcs_settings_t`
   because the presence test cannot compile without the data shape; the loader
   wiring is the green commit. The red run is therefore a runtime red (7 adapter
   + 1 presence failures), not a build error.
2. A2 loads the real golden `lc_devs/LC1..LC5` typed output read-only from
   `tools/migration/golden/lc` and builds the base from the golden
   `lc/lc_cfg.json` value (PowerLimit 80) as a typed `settings` struct. The
   `lc_cfg` loading path itself (including the presence flag) is covered by
   `test_iems_pcs_settings.c`, not round-tripped a second time here.
3. Diff size: 487 added lines across 8 files, of which the new test file is 321.
   Under the ~500 `/interrogate` threshold, above the <400 expectation.

## Residuals (out of scope, per ticket)

- EMS deprecated production path is not connected: the typed
  `iems_ems_settings_t` carries only current keys, and the converter drops
  deprecated keys, so `iems_prio_from_ems_cfg` is not added. It becomes possible
  when the converter carries deprecated information or the loader accepts the
  legacy keys. The EMS resolver stays covered by `test_iems_strategy_priority.c`.
- `price_class` is not connected.
- The adapter is not wired into the coordinator or the strategy loop; no
  production caller of `iems_prio_from_lc_cfg` exists yet.
- Only `PowerLimit` is adapted; other per-LC keys (`Installedcab_coeff` etc.)
  and per-LC multiplicity are untouched.
- The adapter reads the base only from `settings->lc_present` per the ticket;
  callers must pass the presence flag and the value from the same load.
