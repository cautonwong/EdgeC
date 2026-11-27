# P5-03b c10a verify: typed EMS SOC-keep cfg mapper

Unit goal. Add one pure mapper from the typed EMS settings to
`iems_strategy_config_t.u.soc_keep`, with ABSENT kept distinct from a configured
0, thresholds reused from `iems_soc_keep_resolve_thresholds`, failure leaving
cfg untouched, only the soc_keep family written, and debounce 0.

Baseline `6c9b1e6f` (`integration-night-2026-11-27`, 52 slices). Worktree
`/tmp/iems-p5-03b-c10a/wt`, branch `worktree-P5-03b-c10a`. Not pushed, not
merged, `/home/edge/test-platform` untouched.

## Commits

- Red `e636a21e`: header, a stub that returns `IEMS_SOC_CFG_OK` without writing
  cfg, A1-A8 tests, and both CMake registrations. All 8 cases fail
  (`/tmp/p5-03b-c10a-verify/red-ctest.log`, rc 8).
- Green `073f43b9`: implementation. Focused test 8/8
  (`/tmp/p5-03b-c10a-verify/green-ctest.log`, rc 0).
- This file is committed on top of the green commit.

## Changed files

Production, 101 lines including registrations:

- `cmd/iems/iems_soc_keep_cfg.h` (61 lines, data shape and contract)
- `cmd/iems/iems_soc_keep_cfg.c` (35 lines)
- `cmd/iems/CMakeLists.txt` (+1 source in `iems_app_lib`)
- `tests/CMakeLists.txt` (+4 lines for `test_iems_soc_keep_cfg`)

Test, 345 lines:

- `tests/test_iems_soc_keep_cfg.c`

No existing source file changed. `git diff --stat 6c9b1e6f..073f43b9` is
5 files changed, 446 insertions(+), 0 deletions.

## Commands and raw output

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_soc_keep_cfg -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_soc_keep_cfg' --output-on-failure
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
python3 ci/scripts/check_open_closed_plugins.py --root .
```

Configure rc 0 (`configure.log`). Red build rc 0 (`red-build.log`). Red ctest
rc 8 (`red-ctest.log`):

```
[  FAILED  ] test_a1_normal
[  FAILED  ] test_a2_margin_default
[  FAILED  ] test_a3_clamp
[  FAILED  ] test_a4_enable_only_exact_one
[  FAILED  ] test_a5_absent_leaves_cfg_byte_identical
[  FAILED  ] test_a6_bad_input_leaves_cfg_byte_identical
[  FAILED  ] test_a7_only_soc_keep_written
[  FAILED  ] test_a8_property_10k
 8 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
```

Green build rc 0 (`green-build.log`). Green ctest rc 0 (`green-ctest.log`):

```
1/1 Test #138: test_iems_soc_keep_cfg ...........   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

Direct binary rc 0 (`green-direct.log`), 8/8 cases and 10000 property cases:

```
A1 active=20.000000 margin=5.000000 charge=10.000000 enable=1 present=1 -> status=0 | enable=1 active=20.000000 inactive=25.000000 charge=10.000000 debounce=0
A5 ems=NULL present=0 -> status=1
A6 active=nan margin=5.000000 charge=10.000000 enable=1 present=1 -> status=2 | cfg unchanged
A8 property: 10000 cases, ok=2166 absent=2500 bad=5334 violations=0
[==========] tests: 8 test(s) run.
[  PASSED  ] 8 test(s).
```

`clang-format --dry-run --Werror` rc 0 on the three new files.

## Hand calculations

Expected values come from the five-column spec and v3
`Strategy_SocKeep_cfg_update` (`strategy_sockeep.c:55-73`), not from the new
implementation.

A1 normal. Inputs `SocKeepActiveSOC=20`, `SocKeepMargin=5`,
`SocKeepChargePower=10`, `SocKeepModeEnable=1`. The resolver takes a positive
margin as given, so active = clamp(20, 0, 100) = 20 and inactive =
clamp(20 + 5) = 25. `enable` is `1 == 1`, charge is finite, debounce is 0.
Expected `{true, 20, 25, 10, 0}`. Observed matches.

A2 margin default. With active 20, margin 0 gives `0 > 0` false, so the v3 +5
default applies and inactive = 25. Margin -1 likewise gives 25. Margin 10 is
positive, so inactive = 30. Observed 25, 25, 30.

A3 clamp. Active 101 with margin 5 gives active = 100 and inactive =
clamp(106) = 100. Active 0 with margin 0 gives active 0 and inactive 5. Active
99 with margin 10 gives 99 and 100. Observed matches.

A6 invalid input. Active NaN fails the resolver's finite check. Margin NaN
fails the same check. Charge NaN or Inf passes the resolver and then fails the
mapper's `isfinite` check. Active -1 fails the resolver's non-negative check.
A NULL ems with `ems_present=true` fails before any dereference. A NULL cfg
fails the first guard. Each path returns before its first assignment to cfg, so
a cfg prefilled with 0xA5 stays 0xA5 byte for byte. Observed status 2
(`BAD_INPUT`) and unchanged cfg in every case.

## Mutations

Each mutation changed only `iems_soc_keep_cfg.c`, rebuilt, ran the focused
ctest, then restored the green file. All four mutations made the focused test
red; the restored tree is green (`restore-ctest.log`, rc 0).

| # | Mutation | Failing cases | Evidence | Log |
| --- | --- | --- | --- | --- |
| a | margin <= 0 ignores the +5 default and adds 0 | A2, A3 | `A2 ... inactive=20.000000`, `20 != 25`; `A3 ... inactive=0.000000`, `0 != 5` | `mutation-a.log` |
| b | `enable` is always true | A4, A8 | `A4 enable=0 ... enable=1`, `1 != 0`; A8 violations 1876 | `mutation-b.log` |
| c | ABSENT also zeroes `u.soc_keep` | A5, A8 | A5 memory diff against the 0xA5 pattern; A8 violations 2500 | `mutation-c.log` |
| d | non-finite charge accepted | A6, A8 | `A6 charge=nan ... status=0`, `0 != 2`; A8 violations 998 | `mutation-d.log` |

All mutation ctest runs rc 8. Logs live in `/tmp/p5-03b-c10a-verify/`.

## Guards (A10)

| Guard | rc | Log |
| --- | --- | --- |
| `check_no_dynamic_memory.py` | 0 | `guard-check_no_dynamic_memory.log` |
| `check_stack_usage.py` | 0 | `guard-check_stack_usage.log` |
| `check_alloc_null.py` | 0 | `guard-check_alloc_null.log` |
| `check_component_boundary.py` | 0 | `guard-check_component_boundary.log` |
| `check_plane_isolation.py` | 0 | `guard-check_plane_isolation.log` |
| `check_open_closed_plugins.py` | 0 | `guard-check_open_closed_plugins.log` |

Guard logs live in `/tmp/p5-03b-c10a-verify/`.

## Residuals

- The ticket excluded full ctest, gates, ASAN, and v3 trajectory comparison;
  none ran.
- No loader, schema, converter, or app host change. The host still has to call
  this mapper and pass the presence flag from the same load as the settings.
- `ems == NULL` with `ems_present == true` returns `BAD_INPUT`. The ticket did
  not name this case; it is tested and documented because the alternative is a
  NULL dereference.
- The 446-line diff is mostly the 345-line test. Production is 101 lines,
  within the ticket's estimate.
