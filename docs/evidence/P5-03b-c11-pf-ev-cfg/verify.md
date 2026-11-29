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
- Red `941e9588` (interrogate round 2, findings 1-2): the A3b loader enum test
  and the converter numeric/enum/format-document tests. On `77c4975d` the
  loader still accepts `ctrl_enable=2`, `PCUEnCtrl=2` and `reactive_mode=3`,
  and the converter still emits `Infinity` and `5000000000` artifacts.
- Green `9a7b16d7`: bounded integer read helper and the three enum reads, ems
  schema bounds, `is_number`/`is_integer`/`allow_nan=False`, header and mapper
  prose. Focused tests and guards green.
- This file starts on top of `9a7b16d7`.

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

Round 2 diff (`77c4975d..9a7b16d7`):

```
 cmd/iems/iems_config_loader.c      | 12 ++++++--
 cmd/iems/iems_config_loader_priv.h |  5 ++++
 cmd/iems/iems_pcs_settings.c       | 18 ++++++++++--
 cmd/iems/iems_pcs_settings.h       |  9 ++++--
 cmd/iems/iems_strategy_host_cfg.c  |  4 ++-
 config/schema/ems.schema.json      | 12 ++++++--
 tests/test_config_convert.py       | 45 +++++++++++++++++++++++++++++
 tests/test_iems_pcs_settings.c     | 59 ++++++++++++++++++++++++++++++++++++++
 tools/migration/config_schema.py   | 25 +++++++++++++---
 tools/migration/convert_config.py  |  3 +-
 10 files changed, 175 insertions(+), 17 deletions(-)
```

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1 shape | `iems_ems_pf_t`, `iems_ems_ev_t`, `pf`/`ev` at the end of `iems_ems_settings_t`; fields use the v3 JSON names |
| Rule 2 one key-count constant | `IEMS_EMS_SETTINGS_SCALAR_KEYS` 18 -> 30; `k_ems_keys` grows by 12; the existing static assert still pins `SCALAR + 2` |
| Rule 2 absent vs explicit 0 | `memset` then `s.pf = v3 initializer` before parsing, so a missing key keeps the default and an explicit 0 overwrites it |
| Rule 2 PF defaults | loader `0/0/0.97/0.02/5.0/2/2/3` from `jsonct.c:54-62` |
| Rule 2 EV defaults | zero (v3 `jsonct.c:43-45` zeroes the two PCU fields, the rest are zero-initialized) |
| Rule 2 representation | int keys via `iems_config_get_int`, double keys via `_get_double`; `ctrl_enable`/`PCUEnCtrl` 0..1 and `reactive_mode` 0..2 via `iems_config_get_int_range`; no other semantic range check in the loader |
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
| `reactive_mode=3` / `-1` | outside 0..2 (programmatic struct; the loader rejects these) | `0` |

## A4 independent hand calculation

Explicit `PCUEnCtrl=1, MaxLoadLimit=10, ExpansionStart=5, PCUPowerLimit=20`:
enable `1 == 1` true; `max_load_kw=10`; `overload_start_kw=5`;
`ev_cp_max_kw=20`; `ev_grid_threshold_kw = 10 > 0 ? 10 : 0 = 10`;
`ev_phase` zero. `MaxLoadLimit=0` keeps `max_load_kw=0` and makes the
threshold 0. `PCUEnCtrl=0/2/-1` disables EV while the values still map (2 and
-1 are programmatic structs; the loader rejects them).

## Interrogate round 2 (2026-11-29): fail-closed ranges and converter numeric safety

Three verified findings on `77c4975d`:

1. Loader range gaps. `ctrl_enable`/`PCUEnCtrl` outside 0..1 and
   `reactive_mode` outside 0..2 loaded, then the mapper silently disabled
   PF/EV or coerced the mode.
2. Converter numeric safety. `config_schema.py` accepted non-finite numbers
   (`target_pf: 1e999` became `Infinity`) and integers beyond int32
   (`MaxLoadLimit: 5000000000`), producing artifacts the strict loader
   rejects.
3. The ticket's A3b enum-range tests and their evidence were still missing.

### Design and fix

- Loader. `iems_config_get_int_range` is added to the private strict-parsing
  boundary; `iems_config_get_int` delegates to it with `INT_MAX`, so the other
  15 call sites keep their behavior. The three enum/boolean keys read through
  the range helper with inclusive bounds 0/1, 0/1 and 0/2. An out-of-range
  value is `INVALID_VALUE` and `*out` stays byte-identical because the parse
  struct is local and `iems_pcs_settings_load` applies it only on success.
- Schema. `ems.schema.json` carries `minimum`/`maximum` on the same three
  keys, so `convert_config.py` rejects at conversion what the loader rejects
  at load.
- Mapper. `reactive_mode` keeps its 0..2 clamp only as defense for
  programmatically constructed structs; `pf_enabled` and `ev.enable` stay
  pinned to `== 1`.
- Converter. `is_number` requires `math.isfinite` (a bool is not a number and
  an integer too large for a double is not finite after conversion),
  `is_integer` caps at int32, `json_type_name` names both failures, and
  `format_document` uses `allow_nan=False` as the last-line guard.

Fail-closed decision. v3 treats any nonzero `CTRL_ENABLE`/`PCUEnCtrl` as
enabled and keeps running the control loop for an unknown `REACTIVE_MODE`.
This slice deliberately deviates: the loader rejects out-of-range values
instead of silently disabling PF/EV or coercing the mode. A bad config must
fail loudly at the boundary. The mapper clamp remains only for direct struct
construction, and A3 (`reactive_mode=3/-1`) plus A4 (`PCUEnCtrl=2/-1`) pin
that defense.

### A3b tests and hand calculation

New `test_pf_ev_enum_ranges` in `tests/test_iems_pcs_settings.c`:

- `{"ctrl_enable":2}`, `{"ctrl_enable":-1}`, `{"PCUEnCtrl":2}`,
  `{"PCUEnCtrl":-1}`, `{"reactive_mode":3}`, `{"reactive_mode":-1}` each
  return -1 with `INVALID_VALUE` at `ems_cfg.json.<key>` and leave the model
  byte-identical (`assert_memory_equal` against a 0xA5-filled snapshot).
- `ctrl_enable=1, reactive_mode=2, PCUEnCtrl=1` and all-zero load OK.

Observed green:

```
A3b ctrl_enable=2 -> INVALID_VALUE ems_cfg.json.ctrl_enable: above maximum
A3b ctrl_enable=-1 -> INVALID_VALUE ems_cfg.json.ctrl_enable: below minimum
A3b PCUEnCtrl=2 -> INVALID_VALUE ems_cfg.json.PCUEnCtrl: above maximum
A3b PCUEnCtrl=-1 -> INVALID_VALUE ems_cfg.json.PCUEnCtrl: below minimum
A3b reactive_mode=3 -> INVALID_VALUE ems_cfg.json.reactive_mode: above maximum
A3b reactive_mode=-1 -> INVALID_VALUE ems_cfg.json.reactive_mode: below minimum
[  PASSED  ] 14 test(s).
```

### Converter numeric and enum tests

New in `tests/test_config_convert.py`:

- `test_ems_numeric_bounds_reject`: `target_pf:1e999` fails with
  `TYPE_MISMATCH target_pf: expected number, got non-finite number`;
  `MaxLoadLimit:5000000000` and the old key `Pmlmax:5000000000` fail with
  `TYPE_MISMATCH ...: expected integer, got integer outside int32`. No output
  file is written.
- `test_ems_enum_bounds_reject`: `ctrl_enable:2` fails with
  `MAXIMUM ctrl_enable`, `reactive_mode:3` with `MAXIMUM reactive_mode`, and
  `PCUEnCtrl:-1` with `MINIMUM PCUEnCtrl`.
- `test_format_document_refuses_non_finite`: `format_document` raises
  `ValueError` for an infinite value.

### Repro before and after

Harness is the interrogate `c11_pipeline` (real loader and mapper), rebuilt
against this worktree at `9a7b16d7`. Cases are
`/tmp/iems-c11-interrogate-a/wt/repro/cases`.

Before (`77c4975d`, log `repro-before-ev2.log`, `repro-before-mode3.log`):

```
$ c11_pipeline cases/ev2
rc=0 ems_present=1
loader: ctrl_enable=0 ... reactive_mode=0
loader: PCUEnCtrl=2 MaxLoadLimit=10 ExpansionStart=5 PCUPowerLimit=20
host: pf_enabled=0 ... ev_enable=0 max_load=10 overload_start=5 threshold=10 cp_max=20

$ c11_pipeline cases/mode3
rc=0 ems_present=1
loader: ctrl_enable=1 ... reactive_mode=3
host: pf_enabled=1 mode=0 ...
```

After (`9a7b16d7`, log `repro-after.log`):

```
$ c11_pipeline cases/ev2
load error: INVALID_VALUE ems_cfg.json.PCUEnCtrl: above maximum
rc=-1 ems_present=0

$ c11_pipeline cases/mode3
load error: INVALID_VALUE ems_cfg.json.reactive_mode: above maximum
rc=-1 ems_present=0
```

`absent` and `zeros` still load. `zeros` maps to the documented fallbacks
(`target=0.97`, `p_min=2.5`, `cycle=1`, `start=0`, `hold=3`).

Converter repro before (`repro-conv-after-*.log` are the matching after logs):

```
$ convert_config.py --family ems --root <target_pf 1e999> --out ...
WROTE 1 file(s)
{
  "schema_version": "1.0.0",
  "target_pf": Infinity
}

$ convert_config.py --family ems --root <MaxLoadLimit 5000000000> --out ...
WROTE 1 file(s)
{
  "MaxLoadLimit": 5000000000,
  "schema_version": "1.0.0"
}
```

The strict loader rejects both old artifacts (`repro-loader-rejects-old-artifacts.log`):
`INVALID_JSON ems_cfg.json: parse failed` for the `Infinity` literal and
`INVALID_TYPE ems_cfg.json.MaxLoadLimit: expected integer` for the int32
overflow. After the fix both conversions fail with the `TYPE_MISMATCH`
messages above, rc=1, and write no output.

### Red and green

Red at `941e9588` (`red2-pcs-settings.log`, `red2-convert.log`):

```
$ cmake --build build --target test_iems_pcs_settings
$ ./build/tests/test_iems_pcs_settings
[  ERROR   ] --- 0 != -1            # test_pf_ev_enum_ranges, ctrl_enable=2 accepted
[  FAILED  ] test_pf_ev_enum_ranges
$ python3 tests/test_config_convert.py
FAIL: test_ems_enum_bounds_reject (ctrl_enable, reactive_mode, PCUEnCtrl)
FAIL: test_ems_numeric_bounds_reject (target_pf, MaxLoadLimit, Pmlmax)
FAIL: test_format_document_refuses_non_finite
Ran 23 tests ... FAILED (failures=7)
```

Green at `9a7b16d7` (`final-ctest.log`, `final-convert.log`):

```
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pcs_settings|test_iems_strategy_host_cfg' --output-on-failure
100% tests passed, 0 tests failed out of 2
$ python3 tests/test_config_convert.py
Ran 23 tests in 2.913s
OK
$ python3 tools/migration/convert_config.py --family ems --root tests/guards/fixtures/config_convert_pf_ev_src --out /tmp/p5-03b-c11-pf-ev-cfg-verify/pf_ev_conv_out
WROTE 1 file(s)
$ python3 tools/migration/config_schema.py --root /tmp/p5-03b-c11-pf-ev-cfg-verify/pf_ev_conv_out --mode converted
RESULT OK: 0 error(s), 0 warning(s), 0 uncovered file(s)
```

The source-root check (`--root /home/edge/iems_v3/config`) also reports
0 uncovered and 0 SKIP. Its rc is 1 from a pre-existing plaintext secret in
`stactrl_mqtt.json`, unrelated to this change. Goldens under
`tools/migration/golden/` stay byte-identical (empty `git diff`).

### Interrogate round 2 mutation table

Each mutation was applied to `9a7b16d7`, the focused check re-run red, then
the file restored with `git checkout -- <file>` and the same check re-run
green. Logs are `mutation-m<N>.log` and `mutation-m<N>-restore.log`.

| Id | Mutation | Red check | Red rc | Restore rc |
| --- | --- | --- | --- | --- |
| m1 | `ctrl_enable` loader max 1 -> 2 | `test_pf_ev_enum_ranges` | 1 | 0 |
| m2 | `PCUEnCtrl` loader max 1 -> 2 | `test_pf_ev_enum_ranges` | 1 | 0 |
| m3 | `reactive_mode` loader max 2 -> 3 | `test_pf_ev_enum_ranges` | 1 | 0 |
| m4 | drop `maximum` from the `ctrl_enable` schema | `test_ems_enum_bounds_reject` (ctrl_enable) | 1 | 0 |
| m5 | `is_number` back to a plain isinstance check | `test_ems_numeric_bounds_reject` (target_pf) | 1 | 0 |
| m6 | `is_integer` without the int32 cap | `test_ems_numeric_bounds_reject` (MaxLoadLimit, Pmlmax) | 1 | 0 |
| m7 | drop `allow_nan=False` | `test_format_document_refuses_non_finite` | 1 | 0 |

Note for m5. Removing `is_number`'s finite check lets the value reach
`format_document`, whose `allow_nan=False` raises before any `TYPE_MISMATCH`
line is printed. The test is red because the pinned diagnostic is absent.
The two guards are independent and each has its own mutation (m5 and m7).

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
- Round 2 fail-closed deviation: the loader rejects `ctrl_enable`/`PCUEnCtrl`
  outside 0/1 and `reactive_mode` outside 0..2, where v3 treats nonzero as
  enabled and keeps running an unknown mode. This is intentional; the mapper
  clamp is now defense for programmatically built structs only.
- `format_document` raises `ValueError` rather than a `ConvertError`, and
  `main` does not catch it. It is unreachable through the CLI after the
  `is_number` check, so a future transform that produced a non-finite would
  surface as a traceback instead of a `FAIL` line.
- The `config_schema.py --root /home/edge/iems_v3/config` source-mode run has
  rc=1 from the snapshot's plaintext `stactrl_mqtt.json` pass. That is the
  existing `PLAINTEXT_SECRET` finding, not this slice; uncovered files and
  SKIP lines are both 0.
