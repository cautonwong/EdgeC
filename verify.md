# P5-03b c10b verify: EMS settings to host config assembly

Unit goal. Add one pure assembly function, `iems_strategy_host_cfg_from_ems`,
that turns typed EMS settings plus the presence flag into an
`iems_strategy_host_config_t`. It composes the existing c10a SOC-keep mapper
and the c3 TOU periods mapper, disables PF and EV, zeroes `ev_phase`, and sets
`beat_ms` to 100. ABSENT and any mapper failure leave `out` byte-for-byte
unchanged.

Ticket. `/home/edge/migration/p5-03b-c10b-host-cfg-2026-11-28.md`

Baseline `139991be` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c10b/wt`, branch `worktree-P5-03b-c10b`. Not pushed, not
merged, `/home/edge/test-platform` untouched.

## Commits

- Red `ebe8eecf`: header, stub returning `IEMS_HOST_CFG_OK` without writing
  `out`, A1-A6 tests, both CMake registrations. Focused test 0/6, ctest rc 8
  (`/tmp/p5-03b-c10b-verify/red-ctest.log`).
- Green `bbe1e820`: implementation. Focused test 6/6, ctest rc 0
  (`/tmp/p5-03b-c10b-verify/green-ctest.log`, `green-run.log`).
- This file on top of the green commit.

## Change files

```
cmd/iems/iems_strategy_host_cfg.h        new  73 lines (status enum, contract)
cmd/iems/iems_strategy_host_cfg.c        new  42 lines (only implementation)
tests/test_iems_strategy_host_cfg.c      new 470 lines (A1-A6)
cmd/iems/CMakeLists.txt                  +1 (iems_app_lib source)
tests/CMakeLists.txt                     +3 (test registration)
```

`git diff --stat 139991be..bbe1e820`: 5 files changed, 589 insertions(+).

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1 shape and signature | `iems_strategy_host_cfg.h`, `iems_host_cfg_status_t` with OK=0 |
| Rule 2 NULL/cap=0 | first two checks, before ABSENT |
| Rule 2 ABSENT, out unchanged | early `IEMS_HOST_CFG_ABSENT` return |
| Rule 2 present, SOC then TOU | local zeroed cfg, `iems_soc_keep_cfg_apply`, then `iems_coordinator_plan_from_ems`; each failure returns BAD_INPUT before writing `out` |
| Rule 2 out fields | local cfg filled, then one `*out = cfg` assignment |
| Rule 3 purity | no IO, clock, globals or allocation; no new global or allocator in the source |
| Invariant OK fields | A1 golden, A5 disabled, A6 property |
| Invariant ABSENT/BAD_INPUT atomic | A2, A3, A4 assert `memcmp` against the prefilled `out` |
| Same input, same output | deterministic assembly, A6 fixed seed |

## A1 independent hand calculation

SOC-keep (c10a spec, v3 Strategy_SocKeep_cfg_update):

- `enable = (SocKeepModeEnable == 1) = (1 == 1) = true`
- margin 5 > 0, so it is used as given: `inactive = active + margin = 20 + 5 = 25`
- `active = 20`, `charge_kw = 10`, `debounce_ms = 0`
- expected `{1, 20, 25, 10, 0}`

TOU (c3 spec, seconds of day, positive discharge, negative charge):

- slot 0: 08:00 to 12:00 = `8*3600+0*60 = 28800` to `12*3600+0*60 = 43200`,
  power -50, soc_min 10, soc_max 90, price NONE
- slot 1: 18:00 to 22:00 = `18*3600 = 64800` to `22*3600 = 79200`,
  power 80, soc_min 5, soc_max = -1 -> 100, price NONE

Host extras: PF/EV are hard-coded off, so `pf_enabled = false`,
`ev_grid_threshold_kw = 0`, `ev_cp_max_kw = 0`; `ev_phase` is zero;
`beat_ms = 100`; `coord` is the borrowed pointer; `periods` points at the
caller buffer and `period_count = 2`.

The test asserts exactly these values, derived above from the two family
specs, not from a run of the assembly.

## Acceptance commands and raw output

All commands run in `/tmp/iems-p5-03b-c10b/wt`.

### Configure

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
-- Configuring done (1.9s)
-- Generating done (0.9s)
-- Build files have been written to: /tmp/iems-p5-03b-c10b/wt/build
rc=0
```

### Red (stub, commit ebe8eecf)

```
$ cmake --build build --target test_iems_strategy_host_cfg -j"$(nproc)"   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_host_cfg' --output-on-failure
[==========] tests: 6 test(s) run.
[  FAILED  ] tests: 6 test(s), listed below:
[  FAILED  ] test_a1_golden
[  FAILED  ] test_a2_absent
[  FAILED  ] test_a3_bad_input
[  FAILED  ] test_a4_capacity
[  FAILED  ] test_a5_disabled
[  FAILED  ] test_a6_property_10k
0% tests passed, 1 tests failed out of 1
ctest rc=8
```

### Green (implementation, commit bbe1e820)

```
$ cmake --build build --target test_iems_strategy_host_cfg -j"$(nproc)"   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_host_cfg'
1/1 Test #174: test_iems_strategy_host_cfg ......   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
ctest rc=0
```

Direct binary output (`/tmp/p5-03b-c10b-verify/green-run.log`):

```
A1 ems: SocKeepModeEnable=1 ActiveSOC=20.000000 Margin=5.000000 ChargePower=10.000000 tou_count=2
A1 out: soc_keep enable=1 active=20.000000 inactive=25.000000 charge=10.000000 debounce=0 period_count=2 pf_enabled=0 ev_threshold=0.000000 ev_cp_max=0.000000 beat_ms=100
A1 periods[0]: start=28800 end=43200 power=-50.000000 soc=(10.000000,90.000000) price=0
A1 periods[1]: start=64800 end=79200 power=80.000000 soc=(5.000000,100.000000) price=0
A2 ems=set -> status=1
A2 ems=NULL -> status=1
A3 case=soc active NaN -> status=2
A3 case=soc margin NaN -> status=2
A3 case=soc charge Inf -> status=2
A3 case=tou start minute 60 -> status=2
A3 case=ems NULL while present -> status=2
A3 NULL args and cap=0 -> status=BAD_INPUT, out intact
A4 cap=1 tou_count=2 -> status=2
A4 cap=6 tou_count=2 -> status=0 count=2
A5 out: soc_keep enable=0 active=20.000000 inactive=25.000000 charge=10.000000 debounce=0 period_count=2 pf_enabled=0 ev_threshold=0.000000 ev_cp_max=0.000000 beat_ms=100
A6 property: 10000 cases, ok=357 absent=2507 bad=7136 violations=0
[==========] tests: 6 test(s) run.
[  PASSED  ] 6 test(s).
```

A6 uses a fixed xorshift seed, so the 10000-case split is deterministic. The
OK share is low because random time and SOC fields hit the invalid pools
often; every OK case still checks the full `out` shape and every failure case
checks the untouched `out`.

## Mutation table (A7)

Each mutation was applied to `cmd/iems/iems_strategy_host_cfg.c` after green,
rebuilt, and run through the focused test. The file was then restored with
`git checkout` and the focused test re-run green. Logs are
`/tmp/p5-03b-c10b-verify/mutation-<x>.log` and
`mutation-<x>-restore.log`.

| Mutation | Change | ctest rc | Tests that turned red | Restore rc |
| --- | --- | --- | --- | --- |
| a | SOC mapper call removed | 8 | A1, A3, A5, A6 | 0 |
| b | TOU mapper call replaced by `*period_count = 0` | 8 | A1, A3, A4, A6 | 0 |
| c | ABSENT path writes zeroed `out` | 8 | A2, A6 | 0 |
| d | `cfg.pf_enabled = true` | 8 | A1, A5, A6 | 0 |

## Guards

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .   rc=0
$ python3 ci/scripts/check_stack_usage.py --root .         rc=0
$ python3 ci/scripts/check_alloc_null.py --root .          rc=0
$ python3 ci/scripts/check_component_boundary.py --root .  rc=0
$ python3 ci/scripts/check_plane_isolation.py --root .     rc=0
$ python3 ci/scripts/check_open_closed_plugins.py --root . rc=0
```

All six reported "No new violations" / "clean". Logs are
`/tmp/p5-03b-c10b-verify/guard-*.log`.

## Residual

- Diff is 589 lines against the ticket's expected `<300`. The test file alone
  is 470 lines because A1-A6 plus the 10k property are all required; the
  implementation is 42 lines and the header 73.
- During mutation rebuilds the coverage runtime printed a `libgcov` timestamp
  warning for `iems_strategy_host_cfg.c.gcda`; it comes from rebuilding the
  same object with changed content and does not affect the test result.
- Full ctest, ASAN/UBSAN/TSAN and gates were not run, per the ticket.
- `*period_count` is 0 after BAD_INPUT from the TOU mapper, because
  `plan_from_ems` owns that write and documents it; `out` stays untouched.
