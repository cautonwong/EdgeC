# P5-03b c11 verify: PF/EV typed cfg source

Unit goal. Add the 12 v3 `ems_cfg.json` PF/EV keys to the ems schema, the
typed `iems_ems_settings_t`, the strict loader, and
`iems_strategy_host_cfg_from_ems`, with PF/EV defaulting to off and every
fallback resolved in exactly one of the two places v3 resolves it: the loader
presets the v3 initializer values for absent keys, and the mapper applies the
v3 `pf_load_config` fallbacks for invalid values. No app wiring, sampling
point, EV phase constant, or `DemandWin`/`EnExpansion` semantics.

Ticket. `/home/edge/migration/p5-03b-c11-pf-ev-cfg-2026-11-29.md`

Baseline `01a2c7b5` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c11-pf-ev-cfg/wt`, branch `worktree-P5-03b-c11-pf-ev-cfg`.
Not pushed, not merged. `/home/edge/EdgeC`, `/home/edge/test-platform` and
`/tmp/iems-integration/wt` untouched.

## Commits

- Red `0b03cce9`: typed PF/EV structs and the 30-key count, the 12 key names in
  the loader whitelist (a scaffold so the tests compile), the new loader/mapper/
  converter tests, and the converter fixture/golden. Parsing, mapping and schema
  stay absent, so the new behavior fails.
- Green `e0241054`: schema, PF preset and parsing, mapper, and the header/spec
  prose. Focused tests green.
- This file on top of the green commit.

## Change files

```
$ git diff --stat 01a2c7b5..e0241054
 cmd/iems/iems_pcs_settings.c                       |  41 ++
 cmd/iems/iems_pcs_settings.h                       |  41 +-
 cmd/iems/iems_strategy_host_cfg.c                  |  37 +-
 cmd/iems/iems_strategy_host_cfg.h                  |  15 +-
 config/schema/ems.schema.json                      |  36 ++
 .../config_convert_pf_ev_src/_convert_case.json    |   6 +
 .../fixtures/config_convert_pf_ev_src/ems_cfg.json |  14 +
 tests/test_config_convert.py                       |  40 ++
 tests/test_iems_pcs_settings.c                     | 119 +++++-
 tests/test_iems_strategy_host_cfg.c                | 433 ++++++++++++++++++++-
 tools/migration/golden/ems_pf_ev/ems_cfg.json      |  15 +
 11 files changed, 779 insertions(+), 18 deletions(-)
```

`tools/migration/golden/ems/ems_cfg.json` is not in the diff; it stays
byte-identical.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1 shape | `iems_ems_pf_t`, `iems_ems_ev_t`, `pf`/`ev` at the end of `iems_ems_settings_t`; fields use the v3 JSON names |
| Rule 2 one key-count constant | `IEMS_EMS_SETTINGS_SCALAR_KEYS` 18 -> 30; `k_ems_keys` grows by 12; the existing static assert still pins `SCALAR + 2` |
| Rule 2 absent vs explicit 0 | `memset` then `s.pf = v3 initializer` before parsing, so a missing key keeps the default and an explicit 0 overwrites it |
| Rule 2 PF defaults | loader `0/0/0.97/0.02/5.0/2/2/3` from `jsonct.c:54-62` |
| Rule 2 EV defaults | zero (v3 `jsonct.c:43-45` zeroes the two PCU fields, the rest are zero-initialized) |
| Rule 2 representation | int keys via `iems_config_get_int`, double keys via `_get_double`; no semantic range check in the loader |
| Rule 3 PF mapper | `pf_enabled = ctrl_enable == 1`; mode 0..2 else 0; target/deadband/p_min/cycle/delay/hold fallbacks per `strategy_pf_ctrl.c:82-120`, deadband epsilon `1e-6` included |
| Rule 3 EV mapper | enable `PCUEnCtrl == 1`; `max_load_kw`, `overload_start_kw`, `ev_cp_max_kw`, `ev_grid_threshold_kw`; `ev_phase` left zero |
| Rule 3 failure semantics | no new PF/EV failure path; NULL/cap/ABSENT/BAD_INPUT still leave `*out` byte-identical |
| Rule 4 purity | mapper has no IO/clock/global/allocation; loader only reads |
| Invariant default/absent | A1 loader test |
| Invariant explicit key | A2 loader and mapper tests |
| Invariant PF disabled with nonzero fields | A2 `ctrl_enable` 0/2/-1 cases and A9 reference |
| Invariant ABSENT untouched | existing A2 host test plus A9 |
| Invariant unknown/bad input fail closed | A8 loader test |
| Determinism | A9 fixed-seed 10k property |

## A1 independent hand calculation

Input `{"schema_version":"1.0.0"}`.

- Loader: PF keys absent, so the preset survives: `ctrl_enable=0`,
  `reactive_mode=0`, `target_pf=0.97`, `deadband=0.02`,
  `low_power_limit=5.0`, `adjust_period=2`, `reactive_delay=2`,
  `hold_time=3`. EV keys absent, `memset` leaves all four at 0.
- Mapper from a zero PF snapshot (the host A1 test): `pf_enabled = (0 == 1) =
  false`; target `|0| < 0.8` -> 0.97; deadband `0` < `0.02 - 1e-6` -> 0.02;
  p_min `0 > 0` false -> 2.5; cycle `0` outside `[1,10]` -> 1; delay `0`
  inside `[0,60]` -> 0; hold `0` outside `[1,30]` -> 3; mode 0. EV enable
  false, max/overload/threshold/cp 0, `ev_phase` zero, SOC/TOU/beat unchanged.
- Loader default `low_power_limit=5.0` maps to `p_min=5.0` because `> 0`; the
  two tests pin the two ends separately (loader value 5.0, zero-struct
  fallback 2.5).

## A2 independent hand calculation

Explicit `ctrl_enable=1, reactive_mode=2, target_pf=0.9, deadband=0.05,
low_power_limit=6, adjust_period=5, reactive_delay=0, hold_time=4`.

- Loader copies every value; `reactive_delay=0` survives because the key is
  present (an explicit 0 is not the absent default 2).
- Mapper: enabled `1 == 1` true; mode 2; target `|0.9|` in `[0.8,1.0]` -> 0.9;
  deadband `0.05` in `[0.019999, 0.200001]` -> 0.05; p_min `6 > 0` -> 6;
  cycle 5 in `[1,10]` -> 5; delay 0 in `[0,60]` -> 0; hold 4 in `[1,30]` -> 4.

## A3 independent hand calculation

| Input | Rule | Output |
| --- | --- | --- |
| `target_pf=0.5` | `|0.5|<0.8` | `0.97` |
| `target_pf=-0.5` | `|x|<0.8`, negative sign | `-0.97` |
| `target_pf=1.2` | `|x|>1.0` | `0.97` |
| `target_pf=-1.2` | `|x|>1.0`, negative sign | `-0.97` |
| `deadband=0.01` | `< 0.02-1e-6` | `0.02` |
| `deadband=0.3` | `> 0.2+1e-6` | `0.02` |
| `deadband=0.02-1e-6` | boundary, not `<` | `0.02-1e-6` |
| `deadband=0.2+1e-6` | boundary, not `>` | `0.2+1e-6` |
| `low_power_limit=0` / `-1` | not `> 0` | `2.5` |
| `adjust_period=0` / `11` | outside `[1,10]` | `1` |
| `reactive_delay=-1` / `61` | outside `[0,60]` | `2` |
| `reactive_delay=0` | inside | `0` |
| `hold_time=0` / `31` | outside `[1,30]` | `3` |
| `reactive_mode=3` / `-1` | outside 0..2 | `0` |

## A4 independent hand calculation

Explicit `PCUEnCtrl=1, MaxLoadLimit=10, ExpansionStart=5, PCUPowerLimit=20`:
enable `1 == 1` true; `max_load_kw=10`; `overload_start_kw=5`;
`ev_cp_max_kw=20`; `ev_grid_threshold_kw = 10 > 0 ? 10 : 0 = 10`;
`ev_phase` zero. `MaxLoadLimit=0` keeps `max_load_kw=0` and makes the
threshold 0. `PCUEnCtrl=0/2/-1` disables EV while the values still map.

## Acceptance commands and raw output

All commands run in `/tmp/iems-p5-03b-c11-pf-ev-cfg/wt`.

### Configure and red

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
-- Configuring done (2.0s)
-- Generating done (1.0s)
rc=0
$ cmake --build build --target test_iems_pcs_settings test_iems_strategy_host_cfg -j"$(nproc)"
rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pcs_settings|test_iems_strategy_host_cfg' --output-on-failure
[  FAILED  ] test_a1_golden
[  FAILED  ] test_a5_disabled
[  FAILED  ] test_a6_property_10k
[  FAILED  ] test_a2_pf_explicit
[  FAILED  ] test_a3_pf_fallbacks
[  FAILED  ] test_a4_ev_mapping
[  FAILED  ] test_a5_ev_host_create_guard
[  FAILED  ] test_a9_pf_ev_property_10k
[  FAILED  ] tests: 8 test(s), listed below:   # host cfg 11 run, 3 pass
[  FAILED  ] test_pf_ev_defaults_when_absent
[  FAILED  ] test_pf_ev_explicit_values_load
[  FAILED  ] test_pf_ev_loader_strict
[  FAILED  ] tests: 3 test(s)                  # pcs settings 13 run, 10 pass
0% tests passed, 2 tests failed out of 2
ctest rc=8
$ python3 tests/test_config_convert.py TestConfigConvert.test_pf_ev_ems_keys_convert_to_golden
FAIL ems_cfg.json: UNKNOWN_KEY ctrl_enable
... (12 keys)
RESULT FAIL: ems conversion rejected
FAILED (failures=1), rc=1
```

Logs: `/tmp/p5-03b-c11-pf-ev-cfg-verify/red-build.log`,
`red-ctest.log`, `red-convert.log`.

### Green

```
$ cmake --build build --target test_iems_pcs_settings test_iems_strategy_host_cfg -j"$(nproc)"
rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pcs_settings|test_iems_strategy_host_cfg' --output-on-failure
1/2 Test #174: test_iems_strategy_host_cfg ......   Passed    0.01 sec
2/2 Test #284: test_iems_pcs_settings ...........   Passed    0.07 sec
100% tests passed, 0 tests failed out of 2
ctest rc=0
```

Direct binaries (`green-pcs-settings.log`, `green-host-cfg.log`):

```
A1 defaults: pf={0,0,0.970000,0.020000,5.000000,2,2,3} ev={0,0,0,0.000000}
A2 explicit: pf={1,2,0.900000,0.050000,6.000000,5,0,4} ev={1,10,5,20.000000}
A2 explicit zeros: pf={0,0,0.000000,0.000000,0.000000,0,0,0}
[==========] tests: 13 test(s) run.
[  PASSED  ] 13 test(s).

A2 pf: enabled=1 mode=2 target=0.900000 deadband=0.050000 p_min=6.000000 cycle=5 start=0 hold=4
A3 deadband=0.019999 -> 0.019999
A3 deadband=0.200001 -> 0.200001
A4 ev: enable=1 max_load=10.000000 overload_start=5.000000 cp_max=20.000000 threshold=10.000000
A5 create: host=set error=none
A5 ev_cp_max=0 -> host=NULL error=ev_cp_max
A5 pf_target=NaN -> host=NULL error=pf_target
A9 PF/EV property: 10000 cases, ok=7983 absent=2017 violations=0
[==========] tests: 11 test(s) run.
[  PASSED  ] 11 test(s).
```

The full A3 table is in `green-host-cfg.log`; every line matches the hand
calculation above.

### Converter

```
$ python3 tests/test_config_convert.py
Ran 20 tests in 2.723s
OK
$ python3 tools/migration/convert_config.py --family ems --root tests/guards/fixtures/config_convert_pf_ev_src --out /tmp/pf_ev_conv_out
WROTE 1 file(s), rc=0
$ python3 tools/migration/config_schema.py --root /tmp/pf_ev_conv_out --mode converted
PASS      ems                  1 file(s)
RESULT OK: 0 error(s), 0 warning(s), 0 uncovered file(s)
rc=0
```

The new test also asserts the output key set is `schema_version` plus exactly
the 12 PF/EV keys (absent keys stay absent), and that an unknown `Bogus` key
still fails with `UNKNOWN_KEY Bogus`.

### Guards

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .   rc=0
$ python3 ci/scripts/check_stack_usage.py --root .         rc=0
$ python3 ci/scripts/check_alloc_null.py --root .          rc=0
$ python3 ci/scripts/check_component_boundary.py --root .  rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .     rc=0
$ python3 ci/scripts/check_open_closed_plugins.py --root . rc=0
```

Logs: `/tmp/p5-03b-c11-pf-ev-cfg-verify/guard-*.log`.

## Mutation table (A10)

Each mutation was applied to the green tree, rebuilt, and run through the
focused test. The file was restored with `git checkout` and the same focused
test re-ran green. Logs are `mutation-<x>.log` and `mutation-<x>-restore.log`
under `/tmp/p5-03b-c11-pf-ev-cfg-verify/`.

| Id | Mutation | Red tests | ctest rc | Restore rc |
| --- | --- | --- | --- | --- |
| a | Delete the loader `s.pf = v3 defaults` preset | `test_pf_ev_defaults_when_absent` | 8 | 0 |
| b | `pf_enabled`/`ev.enable` use `!= 0` instead of `== 1` | `test_a2_pf_explicit`, `test_a4_ev_mapping`, `test_a9_pf_ev_property_10k` | 8 | 0 |
| c | Whitelist `low_power_limit` swapped to `low_power_limit_x` | `test_pf_ev_explicit_values_load` | 8 | 0 |
| d | EV enable reads `ExpansionStart` instead of `PCUEnCtrl` | `test_a4_ev_mapping`, `test_a5_ev_host_create_guard`, `test_a9_pf_ev_property_10k` | 8 | 0 |

Notes. (c) swaps the string instead of deleting the element because the static
assert pins the array length; deletion would be a compile failure, not a
behavioral red. The positive explicit-values load is what catches the missing
whitelist entry; A8 is a pure-negative test and cannot see it. (d) uses
`ExpansionStart` because `EnExpansion` is a non-goal key and has no typed field
in this slice; the wrong-key read still proves the enable is pinned to
`PCUEnCtrl`.

## Residual and deviations

- Converter fixture placement adapted. Appending the keys to
  `tests/guards/fixtures/config_convert_src/ems_cfg.json` would change the
  byte-pinned `tools/migration/golden/ems/ems_cfg.json`, which A7 forbids. The
  new fixture is a separate root `tests/guards/fixtures/config_convert_pf_ev_src/`
  and its golden is `tools/migration/golden/ems_pf_ev/ems_cfg.json`. The
  existing golden and the `FAMILIES` walk are untouched.
- Mutation (d) substitutes `ExpansionStart` for the non-goal `EnExpansion`.
- `ev_phase` stays zero. `DemandWin`, `EnExpansion`, `PileMaxPower`,
  `PileMinPower`, `PileAddThreshold`, `PileReduceThreshold` remain unmodeled;
  they are still unknown keys at the loader boundary and fail closed.
- The mapper copies a non-finite PF target/deadband when it is constructed
  directly (the v3 comparisons are false for NaN). The loader rejects
  non-finite JSON numbers and the host `validate` rejects a configured NaN
  target; both are tested.
- v3's initializer also zeroes `PCU_en_ctrl` and `PCU_power_limit`
  (`jsonct.c:43-45`), so "EV all zero" is correct even though v3 does name
  those two keys.
- Red commit contains the header data shape and the key-name whitelist so the
  tests compile; all parsing, mapping and schema behavior is still absent in
  that commit.
- Full ctest, arch gates, fanalyzer and ASAN/UBSAN/TSAN were not run, per the
  ticket. The main thread runs the full battery after merge.
- Existing host-cfg tests that locked PF/EV to zero now assert the
  defaults-off contract: PF fields carry the v3 fallbacks while `pf_enabled`
  is false, and EV stays zero.
