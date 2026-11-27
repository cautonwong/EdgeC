# P5-03b-c2 verify: coordinator single TOU+demand decision source

Unit goal: `iems_coordinator_evaluate_cycle` calls the pure `iems_td_evaluate`
once per cycle as the only TOU+demand decision source, the duplicate TOU/SOC/
demand logic is deleted, and the minute-tick clock helper carries the `+1`
equivalence proof. Existing asserted values in `test_iems_business_engines.c`
and `test_iems_energy_strategy.c` stay unchanged.

## Expected values derived from the spec, not from the implementation

Default planner slots (minute granularity `[start, end)`, spec rule 2):

| slot | minutes | target kW |
| --- | --- | --- |
| 0 | 00:00-08:00 | -100 |
| 1 | 08:00-11:30 | +100 |
| 2 | 11:30-14:00 | -80 |
| 3 | 17:00-21:00 | +120 |

Module interval semantics are `(start_sec, end_sec]` (v3 `jsonct.c:598`). The
clock helper maps a minute tick `m` to `m*60 + 1`. Equivalence proof, for any
integer minute `m` and slot bounds `s`, `e` expressed in minutes:

```
m*60 + 1 in (s*60, e*60]
  <=> m*60 + 1 > s*60  and  m*60 + 1 <= e*60
  <=> m*60 >= s*60     and  m*60 < e*60        (integers, step 60)
  <=> m >= s           and  m < e
  <=> m in [s, e)
```

So 07:59 -> -100, 08:00 -> +100 (start included, previous end excluded),
11:29 -> +100, 11:30 -> -80, 13:59 -> -80, 14:00 -> 0, 16:59 -> 0,
17:00 -> +120, 20:59 -> +120, 21:00 -> 0, 00:00 -> -100, 23:59 -> 0.

Independent boundary derivation for the verifier: at 11:30 the previous slot
(08:00-11:30) contributes `iems_td_second_of_day(11, 30) = 11*3600 + 30*60 + 1
= 41401`, and `41401 > 11*3600 + 30*60 = 41400` fails the `(start, end]` test,
so slot 1 cannot match; slot 2 starts at 41400, and `41401 > 41400`, so slot 2
(-80) wins. The old minute loop read `now_min = 11*60 + 30 = 690` against
`[480, 690)`, also excluding 690. Both conventions switch exactly at 11:30.

SOC gate equivalence (spec rule 5): old gate charged only when `soc < 95` and
discharged only when `soc > 10`; the module blocks charge at `soc >= 95` and
discharge at `soc <= 10`, applied to a signed target. Same decision at every
SOC, including the exact 10.0/95.0 boundaries.

Envelope (spec rule 5): `max_charge_kw = max_discharge_kw =
transformer_capacity_kva`, so a 630 kVA coordinator clamps planner targets to
+/-630 kW and leaves +/-100 kW untouched.

Zero-length slot (spec rule 2): an `08:00-08:00` slot never matched in minute
terms; a non-zero `start == end` period would match the whole day in the
module, so the converter must drop it.

Bad clock (spec invariant): `iems_td_find_period` returns -1 for
`second_of_day >= 86400`, so a clock past the day cannot fall into a
cross-midnight period.

## Commits

- Red: `3ccbe9661d49d29c1e6e06d1c9065bab2c2a8829` (tests only, build green, two tests red)
- Green: `051846b74ebf1ca96cdfddc1d81943ea578f9d61` (implementation + clock-helper test)

## Red run (before the implementation)

```
cmake --build build --target test_iems_tou_demand test_iems_business_engines \
  test_iems_energy_strategy -j2                      # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_tou_demand|test_iems_business_engines|test_iems_energy_strategy' \
  --output-on-failure                                # rc=8, 1 of 3 binaries failed
```

Raw excerpt (`/tmp/p5-03b-c2-verify/red-ctest.log`):

```
[  ERROR   ] --- 0 != -1
[   LINE   ] --- tests/test_iems_tou_demand.c:526: error: Failure!
[  FAILED  ] test_find_period_rejects_bad_clock
...
[  ERROR   ] --- 0.00000 != 630.00000
[   LINE   ] --- tests/test_iems_tou_demand.c:597: error: Failure!
[  FAILED  ] test_coordinator_envelope
[==========] tests: 17 test(s) run.
[  PASSED  ] 15 test(s).
[  FAILED  ] tests: 2 test(s), listed below:
[  FAILED  ] test_find_period_rejects_bad_clock
[  FAILED  ] test_coordinator_envelope
```

Why each red: `iems_td_find_period` matched `second_of_day >= 86400` against a
cross-midnight period (returned 0 where the spec requires -1); the old
coordinator only acted on the `action` field and had no envelope, so a planner
target of 1000 kW with no action produced 0 instead of the 630 kVA cap. The
boundary, SOC, zero-length and demand-flag tests already passed on that
baseline: they pin behavior the switch must preserve, and they fail under the
mutations below.

## Green run (after the implementation)

```
cmake --build build --target test_iems_tou_demand test_iems_business_engines \
  test_iems_energy_strategy -j2                      # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_tou_demand|test_iems_business_engines|test_iems_energy_strategy' \
  --output-on-failure                                # rc=0
```

Raw (`/tmp/p5-03b-c2-verify/green-final-ctest.log`):

```
1/3 Test #132: test_iems_business_engines .......   Passed    0.00 sec
2/3 Test #135: test_iems_tou_demand .............   Passed    0.00 sec
3/3 Test #272: test_iems_energy_strategy ........   Passed    0.01 sec

100% tests passed, 0 tests failed out of 3
```

`test_iems_tou_demand` alone runs 18 tests, 18 passed
(`/tmp/p5-03b-c2-verify/green-test-output.log`). Direct binary runs give
`test_iems_business_engines` 3/3 and `test_iems_energy_strategy` 4/4
(`/tmp/p5-03b-c2-verify/green-test_iems_business_engines-output.log`,
`/tmp/p5-03b-c2-verify/green-test_iems_energy_strategy-output.log`); 25 tests
in all, 0 failures. Its logged tables:

```
second_of_day 00:00 expected 1 got 1
second_of_day 08:00 expected 28801 got 28801
second_of_day 11:30 expected 41401 got 41401
second_of_day 23:59 expected 86341 got 86341
second_of_day 24:00 expected 4294967295 got 4294967295
second_of_day 00:60 expected 4294967295 got 4294967295
boundary 07:59 expected -100.0 got -100.0
boundary 08:00 expected 100.0 got 100.0
boundary 11:29 expected 100.0 got 100.0
boundary 11:30 expected -80.0 got -80.0
boundary 13:59 expected -80.0 got -80.0
boundary 14:00 expected 0.0 got 0.0
boundary 16:59 expected 0.0 got 0.0
boundary 17:00 expected 120.0 got 120.0
boundary 20:59 expected 120.0 got 120.0
boundary 21:00 expected 0.0 got 0.0
boundary 00:00 expected -100.0 got -100.0
boundary 23:59 expected 0.0 got 0.0
```

The unchanged assertions of `test_iems_business_engines.c` and
`test_iems_energy_strategy.c` pass as committed at `58c2998b`; neither file was
edited.

## Mutations (A7)

Each mutation was applied to the green tree, built, run, then restored; the
restored tree is byte-identical to the green commit (`git diff` empty) and the
focused ctest is green again (`/tmp/p5-03b-c2-verify/green-final-ctest.log`).

| mutation | change | red evidence (rc=8) | log |
| --- | --- | --- | --- |
| a | `iems_td_second_of_day` drops `+ 1u` | `test_second_of_day` (00:00 expected 1 got 0), `test_coordinator_tou_minute_boundaries` (08:00 expected 100.0 got -100.0), `test_coordinator_zero_length_slot` (08:00 expected 100.0 got -100.0): 15 passed, 3 failed | `/tmp/p5-03b-c2-verify/mutation-remove-plus-one.log` |
| b | coordinator SOC floor/ceiling 10/95 -> 0/100 | `test_coordinator_soc_gate` (95% charge expected 0.0 got -100.0) and `test_iems_energy_strategy::test_tou_schedule_arbitrage` (line 54, expected 0.0 got -100.0): both binaries failed | `/tmp/p5-03b-c2-verify/mutation-soc-0-100.log` |
| c | envelope cap removed (`max_charge_kw = max_discharge_kw = 1e9`) | `test_coordinator_envelope` (1000.0 expected 630.0): 17 passed, 1 failed | `/tmp/p5-03b-c2-verify/mutation-remove-envelope.log` |

Raw mutation (a) excerpt:

```
second_of_day 00:00 expected 1 got 0
[  ERROR   ] --- 0 != 1
boundary 08:00 expected 100.0 got -100.0
[  ERROR   ] --- -100.00000 != 100.00000
[  FAILED  ] test_second_of_day
[  FAILED  ] test_coordinator_tou_minute_boundaries
[  FAILED  ] test_coordinator_zero_length_slot
```

## Guards (A8)

```
python3 ci/scripts/check_no_dynamic_memory.py --root .   # rc=0
python3 ci/scripts/check_stack_usage.py --root .         # rc=0
python3 ci/scripts/check_alloc_null.py --root .          # rc=0
python3 ci/scripts/check_component_boundary.py --root .  # rc=0
python3 ci/scripts/check_plane_isolation.py --root .     # rc=0
```

Logs: `/tmp/p5-03b-c2-verify/guard-check_*.log`. Note the stack guard's
`ARRAY_DECL` only matches builtin element types, so the
`iems_td_period_t periods[IEMS_MAX_SCHEDULE_SLOTS]` frame array (24 * 40 =
960 bytes) is outside its scan; it is bounded and does not escape the cycle.

## Deviations

1. Spec-internal tension: business rule 2 mandates
   `start_sec = start_hour*3600 + start_minute*60` in the coordinator, while
   an invariant says `iems_td_second_of_day` is the only minute-to-second
   conversion and no other file writes a `*3600` combination. I implemented
   rule 2's explicit slot formula and kept the helper as the only conversion
   of the current clock. Options if the invariant is meant literally:
   (a) keep this (chosen: rule 2 is the specific instruction and a 24:00 end
   slot must still map to 86400), (b) add a slot-boundary helper to the module
   and amend the invariant, (c) compute slots as
   `iems_td_second_of_day(h, m) - 1`, which breaks slots ending at 24:00.
2. New coordinator tests live in `tests/test_iems_tou_demand.c` rather than a
   new target. That target already links `iems_app_lib` and includes
   `cmd/iems`, and it is in the ticket's build/ctest command, so no
   `tests/CMakeLists.txt` change was needed.
3. The `iems_td_second_of_day` test (A3) landed in the green commit, not the
   red one: the function does not exist on the red baseline, and putting the
   call there would have broken the red build that must run the other red
   tests. The parent's red-first scope (boundary/SOC/envelope) is in the red
   commit.

## Residuals

1. Combined demand + low SOC at a charge slot: old coordinator skipped the
   demand raise when `soc <= 10`, leaving the TOU charge target; the module
   raises the target first and the SOC floor then zeroes the positive result.
   The new outcome (0 kW) follows from spec rule 5 (SOC gate lives only in
   `iems_td_evaluate`); no existing assertion covers this corner. The reverse
   case (high SOC at a discharge slot) is unchanged.
2. Invalid clock input: the old minute arithmetic could wrap an out-of-range
   minute into a slot (07:60 -> minute index 480 matched 08:00); the helper now
   returns `UINT32_MAX` and no period matches. Required by spec rules 3 and the
   `second_of_day >= 86400` invariant; only the module level is tested (A4).
3. `price_class` is `IEMS_TD_PRICE_NONE` on every converted period; price.json
   wiring remains the P5-03b non-goal.
4. The envelope uses `transformer_capacity_kva` for both directions. A caller
   that mutates it to <= 0 after `iems_coordinator_init` gets a 0 kW envelope
   (the module clamps negative maxima to 0), while init itself defaults it to
   630. Not specified; not asserted.
5. Not run per the ticket: full ctest, architecture gates, ASAN, fanalyzer;
   nothing in `/home/edge/EdgeC`. No push, no merge.

## For the verifier

The independent boundary derivation is the 11:30 switch in the section above:
slot 1 (08:00-11:30) cannot match `iems_td_second_of_day(11, 30) = 41401`
because `(start, end]` excludes 41400, while slot 2 starts at 41400 and
includes 41401, so -80 kW is the only correct answer. That derivation uses the
spec's interval definitions, not a run of the implementation. Re-run the red
and green commands above from the worktree; the red commit must fail
`test_find_period_rejects_bad_clock` and `test_coordinator_envelope` and the
green commit must pass all three focused binaries.

## Fix round after dev verification (2026-11-27)

Residual 1 was a real behavior change: at 12:00 with TOU charge -80, net 600 over the 500 limit and SOC <= 10, the module raised the target to +100 and the SOC floor then zeroed it, losing the charge. The pre-convergence coordinator skipped the raise at SOC <= 10 and kept -80. The fix keeps the single decision source: `iems_td_evaluate` applies a positive demand raise only when `soc_pct > soc_floor`; a zero baseline still reports `SOC_LIMIT`, a charge baseline keeps its TOU reason.

- Red: `test_coordinator_demand_does_not_override_charge_at_floor` failed with `0.00000 != -80.00000` (`fix-red-ctest.log`).
- Green after the fix: focused ctest 3/3 (`fix-green-ctest2.log`).
- Mutation: remove the `soc_pct > soc_floor` branch -> the new test fails at the same line (`mutation-demand-soc-floor.log`); restore -> focused green (`mutation-demand-soc-floor-restored.log`).
- Expected values from the spec: SOC 5.0 and 10.0 keep -80; SOC 10.1 allows the raise and wins with +100.
