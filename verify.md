# P5-03b-c3 verify: coordinator plan from typed EMS settings

Unit goal: `ems_cfg.json`'s typed `tou[]` converts to `iems_td_period_t[]`
(target power, per-slot SOC bounds), the coordinator exposes settable global
SOC bounds (default 10/95), and a periods entry runs the same single
`iems_td_evaluate` decision as the old planner entry. No production wiring,
JSON parsing, demand-config mapping, or price mapping.

Baseline: `worktree-P5-03b-c2` `433985d0`. Prior c2 evidence is preserved at
that commit; this file covers c3 only.

## Commits

- Red: `1e5fce72bfcabd188f3ebb5ffbe0d0f17723eada` (headers, -1 stubs, tests, CMake)
- Green: `009e23a519a3885fe373b4f64cd9ca20902011d9` (converter, setter, periods entry, old entry delegation)

Diff `433985d0..HEAD`: 8 files, +647/-9 (ticket expected <500; see Deviations).

## Expected values derived from the spec, not the implementation

### A1 conversion, hand derivation

`tou[0] = {St 0:00, En 8:00, Power -100, SOCLower 5, SOCUpper 90}`:
start `0*3600 + 0*60 = 0`; end `8*3600 + 0*60 = 28800`; target `-100`;
soc_min `5`; soc_max `90`; price NONE.

`tou[1] = {St 8:00, En 11:30, Power 100, SOCLower 10, SOCUpper -1}`:
start `8*3600 = 28800`; end `11*3600 + 30*60 = 39600 + 1800 = 41400`;
target `100`; soc_min `10`; `SOCUpperLimit == -1` -> soc_max `100`; price NONE.

Order preserved, `count = 2`, `err = ""` (house loader convention clears err
on entry, `cmd/iems/iems_pcs_settings.c:225`).

### A2 time validity and zero length

- `00:00-00:00` and `08:00-08:00`: `start_sec == end_sec`, v3 never matched
  them and the module would read a non-zero `start == end` as the whole day.
  Skipped; the only output is `08:00-24:00` with end `86400`.
- `EnHour 24` is legal only with `EnMin 0` (v3 `jsonct.c:595` builds
  `end_time` the same way; the module accepts `end_sec <= 86400`).
  `StHour 24`, `EnHour 25`, `StMin/EnMin 60`, and negative fields are invalid.
- A bad later slot rejects the whole table: the valid prefix is not written.

### A4 SOC gate, hand derivation

v3 `get_current_plan` (`jsonct.c:609-616`): `soclower = max(global_min,
SocLower)`, `socup = min(global_max, SocUp)`; `SocUp == -1` means global.
Module (c2 semantics): discharge blocked when `soc <= soclower`, charge
blocked when `soc >= socup`.

Global bounds 15/85 (via `iems_coordinator_set_soc_bounds`, standing in for
`ems.SOCmin/SOCmax`), period does not narrow:
- charge -100 at soc 12: `12 < 85` -> -100 (the floor does not block charge).
- charge -100 at soc 86: `86 >= 85` -> 0 (ceiling blocks charge).
- discharge +100 at soc 14: `14 <= 15` -> 0.
- discharge +100 at soc 15: `15 <= 15` -> 0.
- discharge +100 at soc 16: `16 > 15` -> +100.

Per-slot bounds 15/85 with coordinator defaults 10/95:
`floor = max(10, 15) = 15`, `ceiling = min(95, 85) = 85`, so the same five
expected values hold. This is the reading the "ignore per-slot SOC" mutation
must redden.

### A5 old entry equals new entry

Default planner period table (spec rule 2) is supplied to the new entry
explicitly. 18 scenarios cover the minute-boundary table (07:59, 08:00,
11:29, 11:30, 13:59, 14:00, 16:59, 17:00, 20:59, 21:00, 00:00, 23:59) and the
SOC gates (02:00 at 94.9/95/96, 09:00 at 10.1/10/8). Old target, new target
and the spec expected value must all match.

### A6 setter

`init` writes 10/95. `set_soc_bounds(15, 85)` writes and returns 0.
`(-1, 100)`, `(15, 15)`, `(20, 10)`, `(NaN, 85)`, `(15, +inf)`, NULL coord
return -1 and leave the fields unchanged. `(0, 100)` is legal.

### Verifier's independent derivation

Derive one of these from the spec and compare with the raw run:

1. New entry at 11:30: `iems_td_second_of_day(11, 30) = 11*3600 + 30*60 + 1 =
   41401`. Slot 08:00-11:30 has end 41400, so `41401 <= 41400` is false; slot
   11:30-14:00 has start 41400, so `41401 > 41400` is true -> -80.
2. A4 per-slot discharge at soc 15: `floor = max(10, 15) = 15`, `soc <= floor`
   -> 0.
3. A1 `tou[1]` end: `11*3600 + 30*60 = 41400`.

## Red run (tests committed before the implementation)

```
cmake --build build --target test_iems_coordinator_settings test_iems_tou_demand \
  test_iems_business_engines test_iems_energy_strategy -j2   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_coordinator_settings|test_iems_tou_demand|test_iems_business_engines|test_iems_energy_strategy' \
  --output-on-failure                                         # rc=8
```

Raw (`/tmp/p5-03b-c3-verify/red-ctest.log`):

```
1/4 Test #132: test_iems_business_engines .......   Passed
2/4 Test #135: test_iems_tou_demand .............***Failed
[==========] tests: 21 test(s) run.
[  PASSED  ] 19 test(s).
[  FAILED  ] tests: 2 test(s), listed below:
[  FAILED  ] test_coordinator_periods_matches_planner
[  FAILED  ] test_coordinator_periods_null_table
3/4 Test #136: test_iems_coordinator_settings ...***Failed
[==========] tests: 8 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 7 test(s), listed below:
4/4 Test #273: test_iems_energy_strategy ........   Passed
```

Raw first failures (`red-ctest.log`):

```
A1 rc=-1 count=0 err='stale' p0={0,0,0.0,0.0,0.0,0} ...
[  ERROR   ] --- -1 != 0
A5 07:59 soc=50.0 expected -100.0 old=-100.0 new=0.0
[  ERROR   ] --- -1 != 0
```

The 7 red settings tests are A1, A2 zero-length, A2 invalid times, A3, A4
global, A4 per-slot, A6. The one passing red test is the NULL-argument test,
which the -1 stubs already satisfy. All 19 pre-existing `test_iems_tou_demand`
tests and both older coordinator test binaries stay green on the baseline, so
existing asserted values are unchanged.

## Green run (implementation)

Same build command; then:

```
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_coordinator_settings|test_iems_tou_demand|test_iems_business_engines|test_iems_energy_strategy' \
  --output-on-failure                                         # rc=0
```

Raw (`/tmp/p5-03b-c3-verify/green-ctest.log`):

```
1/4 Test #132: test_iems_business_engines .......   Passed
2/4 Test #135: test_iems_tou_demand .............   Passed
3/4 Test #136: test_iems_coordinator_settings ...   Passed
4/4 Test #273: test_iems_energy_strategy ........   Passed
100% tests passed, 0 tests failed out of 4
```

Direct binary runs (`/tmp/p5-03b-c3-verify/green-settings-direct.log`,
`green-tou-direct.log`):

```
A1 rc=0 count=2 err='' p0={0,28800,-100.0,5.0,90.0,0} p1={28800,41400,100.0,10.0,100.0,0}
A2 zero-length+24:00 rc=0 count=1 err='' p0={28800,86400,-100.0}
A2 invalid[0] St=24:0 En=8:0 rc=-1 count=0 err='tou[0] time out of range'
A2 invalid[1] St=0:0 En=24:30 rc=-1 count=0 err='tou[0] time out of range'
A2 invalid prefix rc=-1 count=0 err='tou[1] time out of range' untouched=111/333.0
A3 tou_count=7 rc=-1 count=0 err='tou_count 7 exceeds 6'
A3 cap=0 rc=-1 count=0 err='cap is 0'
A3 tou_count>cap rc=-1 count=0 err='tou_count 2 exceeds cap 1'
A4 global charge soc12=-100.0 soc86=0.0
A4 global discharge soc14=0.0 soc15=0.0 soc16=100.0
A4 per-slot charge soc12=-100.0 soc86=0.0
A4 per-slot discharge soc14=0.0 soc16=100.0
defaults soc_min=10.0 soc_max=95.0
[==========] tests: 8 test(s) run.
[  PASSED  ] 8 test(s).
A5 07:59 soc=50.0 expected -100.0 old=-100.0 new=-100.0
...
A5 09:00 soc=10.0 expected 0.0 old=0.0 new=0.0
[==========] tests: 21 test(s) run.
[  PASSED  ] 21 test(s).
```

## Guards (A8)

All five ticket guards, run at the green commit:

```
python3 ci/scripts/check_no_dynamic_memory.py --root .      # rc=0
python3 ci/scripts/check_stack_usage.py --root .            # rc=0
python3 ci/scripts/check_alloc_null.py --root .             # rc=0
python3 ci/scripts/check_component_boundary.py --root .     # rc=0
python3 ci/scripts/check_plane_isolation.py --root .        # rc=0
```

Each printed its clean line (logs `/tmp/p5-03b-c3-verify/guard-*.log`), e.g.
`[ZERO_DYNAMIC_MEMORY_GUARD] No new violations.`

## Mutations (A7)

Each was applied to the green tree, built, and run; the file was then restored
and the focused tests re-run green. Logs under `/tmp/p5-03b-c3-verify/`.

| # | mutation | red test(s) | log | restore |
| --- | --- | --- | --- | --- |
| a | converter: `SOCUpperLimit == -1 -> 0.0` | `test_plan_from_ems_a1` | `mutation-a.log` | `mutation-a-restore.log` 8/8 |
| b | converter: zero-length skip removed | `test_plan_from_ems_a2_zero_length_and_end_of_day` | `mutation-b.log` | `mutation-b-restore.log` 8/8 |
| c | converter: per-slot SOC written as 0/100 | `test_plan_from_ems_a4_per_slot_bounds` (and A1) | `mutation-c.log` | `mutation-c-restore.log` 8/8 |
| d | old entry drops the converted table (`period_count = 0`) | `test_coordinator_periods_matches_planner` plus all old-entry tests | `mutation-d.log` | `mutation-d-restore.log`, ctest 4/4 |

Raw red lines:

```
mutation-a: A1 ... p1={28800,41400,100.0,10.0,0.0,0}  -> FAILED test_plan_from_ems_a1
mutation-b: A2 zero-length+24:00 rc=0 count=3 p0={0,0,50.0} -> FAILED
mutation-c: A4 global stays green; FAILED test_plan_from_ems_a1,
            test_plan_from_ems_a4_per_slot_bounds
mutation-d: A5 07:59 expected -100.0 old=0.0 new=-100.0 -> FAILED
```

Mutation (d) is a drift stand-in: it keeps the delegation call but hands the
new entry an empty table, which is the observable effect of the old entry no
longer sharing the single converted plan.

## Decisions and deviations

1. **Diff size**: +647/-9, over the ticket's "<500 expected". 372 lines are
   the acceptance tests (A1-A6, evidence prints, and both A4 readings); no
   production code is speculative. Kept the tests over the soft size estimate.
2. **Negative time fields are invalid**: the spec names only `> 23` / `> 59`
   upper bounds, but `iems_ems_tou_t` fields are `int32_t` and the loader does
   not bound them. A negative hour/minute cannot form a valid second-of-day,
   so the converter rejects it (`tou[i] time out of range`) rather than
   casting to a huge `uint32_t`. Fail-closed, tested.
3. **A4 covers two readings**: the ticket names `ems.SOCmin/SOCmax` (global)
   while mutation (c) targets per-slot SOC. Both are tested with the same
   expected values: global 15/85 through `set_soc_bounds`, and per-slot 15/85
   through the converter with default global bounds.
4. **err is cleared on entry/success**, matching the house loaders
   (`iems_pcs_settings.c:225`); `err` may be NULL or `err_size` 0, in which
   case writing is skipped. The spec lists only `ems/periods/count` as
   required non-NULL.
5. **`cap == 0` is always -1**, including `tou_count == 0`, as the spec
   literally lists it.
6. **`count` is zeroed before argument validation** where the pointer is
   valid; `count == NULL` returns -1 without writing.
7. **Fail-closed means zero writes**: the converter validates every slot
   before the write loop; a bad later slot leaves even the valid prefix
   untouched (tested with sentinels).
8. **Old entry**: `iems_coordinator_evaluate_cycle` still validates `coord`,
   converts the planner with the unchanged static `planner_to_periods`
   (zero-length drop preserved), and delegates. `planner == NULL` or
   `is_schedule_enabled == false` passes an empty table. Existing asserted
   values in `test_iems_business_engines.c` and `test_iems_energy_strategy.c`
   are untouched and green.
9. **New entry validates `periods` before mutating coordinator state**:
   `periods == NULL && period_count > 0` returns -1 with no field/window/PID
   update; `periods == NULL && period_count == 0` is the disabled-schedule
   case and returns 0.
10. **SOC bounds live only in the coordinator**: defaults are written by
    `iems_coordinator_init`; a caller that zeroes the struct without init gets
    0/0 and the module's gate behavior is the caller's error.

## Residuals

- Production callers (`iems_node.c`, app loop) are not wired to the converter
  or the periods entry; the test stands in for the future `ems.SOCmin/SOCmax`
  -> `set_soc_bounds` wiring. No JSON parsing, demand-config mapping, price
  lookup, or `main.c`/`iems_app.c` change (non-goals).
- The anti-reverse "battery full" branch still compares `battery_soc < 95.0`
  as a literal (existing behavior outside this ticket); it is not driven by
  `coord->soc_max_pct`.
- Per the brief, this run did not execute full ctest, arch gates, ASAN,
  fanalyzer, or anything in `/home/edge/EdgeC`. No push, no merge.
- The verifier should re-derive Section "Verifier's independent derivation"
  and re-run the focused command; the mutation logs are evidence for test
  sensitivity, not for expected values.

## Post-interrogation fix (2026-11-27)

One adversary confirmed three findings:
1. CONFIRMED HIGH: the settable charge ceiling was bypassed by the anti-reverse branch's hard literal 95.0. `iems_microgrid_coordinator.c` now uses `coord->soc_max_pct`; `test_coordinator_anti_reverse_respects_soc_ceiling` (bounds 15/85, SOC 86, 25 kW surplus) asserts target 0 and PV limit 175. Mutation (revert to 95.0) red; restored green (`mutation-ceiling*.log`).
2. CONFIRMED LOW: `count == NULL` returned -1 without an err reason; the converter now writes "count is NULL"; the test asserts `strstr(err, "count")`. Mutation (drop the message) red; restored green (`mutation-count-null*.log`).
3. CONFIRMED doc: the zero-length skip was justified as "v3 never matched"; that is false for a non-midnight `start == end` (v3's cross-day branch reads it as all-day). The skip is a deliberate EdgeC choice, matching the c2 planner conversion; the ticket and header comments now say so. No code change.
- Parity probes: 13,271,040 time cases and 3,360 SOC clamp cases, 0 mismatches. No other behavior findings.
