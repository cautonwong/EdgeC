# P5-03b-c4 verify: coordinator consumes the strategy group

Unit goal: the coordinator's P channel has one decision source. Each
`iems_coordinator_evaluate_cycle*` tick builds one `iems_strategy_input_t`
snapshot, calls `iems_coordinator_group_step()` exactly once, and adopts the
group's setpoints only on `IEMS_STRAT_OK`. The inline TOU/demand and
anti-reverse decision code is deleted, not switched. SOC and PF slots stay
NULL: the coordinator has no standalone SOC-keep state (SOC bounds live in
`iems_td_config_t`), and PF is a separate slice.

Baseline: `integration-night-2026-11-27` `a54119e3`.
Worktree: `/tmp/iems-p5-03b-c4/wt`; branch `worktree-P5-03b-c4`.

## Commits

- Red: `119bf038377335e66bc5e8dc5558d258cc1110d0` (header, NULL/BAD_CONFIG
  stubs, full adapter/helper tests, CMake entries)
- Green: `88dd95428ad1fae9967e18c2d0f9f3ad01bbd043` (adapters, helper,
  coordinator migration; one test fixture line fixed: the demand-limit
  snapshot now mirrors the coordinator, see Deviations)

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 economic adapter, one `iems_td_evaluate` | `cmd/iems/iems_coordinator_strategies.c:72-115` |
| 1 anti-rev adapter, former PID/PV envelope | `cmd/iems/iems_coordinator_strategies.c:117-171` |
| 2 helper, one group call, returns final->result | `cmd/iems/iems_coordinator_strategies.c:173-178` |
| 3 slots: economic/anti-rev non-NULL, SOC/PF NULL | `cmd/iems/iems_microgrid_coordinator.c:168-174` |
| 4 differences listed and pinned | "Old to new difference table" below |
| 5 non-OK not adopted | `cmd/iems/iems_microgrid_coordinator.c:175-185` |
| 6 adapters allocate/clock/IO free | static ops tables, `memset` on stack outputs only |
| 7 public API/struct layout unchanged | `iems_microgrid_coordinator.h` untouched |

## Old to new difference table

The old code is `a54119e3:cmd/iems/iems_microgrid_coordinator.c:138-197`
(TD decision + anti-reverse PID). The group order is
`cmd/iems/iems_strategy_group.h:5-31` (contract §4.7 with the c3 PF
correction). "Parity" means the new value equals the old for the same input;
the pinned test is in `tests/test_iems_coordinator_strategies.c` or an
existing coordinator test that was not edited.

| case | old value | new value | basis | pinned by |
| --- | --- | --- | --- | --- |
| TOU target / transformer clamp / SOC gate | `iems_td_evaluate` target | same target, `PCS_P` set | parity, c2/c3 keep `iems_td_evaluate` as the TD source | `test_economic_tou_target`, `test_economic_transformer_envelope`, `test_economic_soc_gate`, `test_coordinator_soc_gate`, `test_coordinator_envelope` |
| demand LIMIT | `max(net, window)-limit`, SOC floor gate | same expression in the adapter | parity; `iems_td_demand.h` LIMIT semantics | `test_economic_demand_limit`, `test_coordinator_demand_flag`, `test_iems_business_engines` scenario 2 |
| demand-shaving flag | `demand_active && target > 0` after TD | same expression in the adapter, before anti-rev | parity (adapter runs before the LIMIT step) | `test_economic_demand_limit`, `test_coordinator_demand_flag` |
| anti-rev not triggered (`grid >= deadband`) | P unchanged, PV full, PID D reset/I decay | same | parity, formula copied from baseline lines 191-197 | `test_anti_rev_passthrough`, `test_anti_rev_decays_when_idle_then_recharges` |
| anti-rev below SOC ceiling | `P = TD - pid_out` | same, `pid_out` from the same formula | parity, baseline lines 166-190 | `test_anti_rev_charges_below_ceiling`, `test_group_matrix_real_adapters`, `test_iems_business_engines` scenario 3 |
| anti-rev at/above SOC ceiling | P unchanged, `pv_limit = pv - (deadband-grid)` | same, `PV_LIMIT` bit carries it | parity, baseline lines 184-190 | `test_anti_rev_curtails_pv_at_ceiling`, `test_coordinator_anti_reverse_respects_soc_ceiling` |
| PV limit when no PV bit | `p_pv` (full) | `p_pv` when `PV_LIMIT` is clear | parity | `test_anti_rev_passthrough`, `test_anti_rev_charges_below_ceiling` |
| invalid clock (`hour>23` or `minute>59`) | `iems_td_second_of_day` -> `UINT32_MAX` -> no period -> 0 | `minute_of_day = UINT16_MAX` -> `UINT32_MAX` -> no period -> 0 | same observable; encoding documented in `iems_coordinator_strategies.h` | `test_coordinator_invalid_clock_no_period`, `test_economic_invalid_clock_is_no_period` |
| second-granular period table | exact `start_sec/end_sec` | exact via `iems_coordinator_strategy_ctx_t` (consumer_ctx) | the port's `iems_plan_t` is minute-granular; the ctx keeps `evaluate_cycle_periods` precision (no behavior change) | existing `test_coordinator_periods_matches_planner` (minute-aligned); no sub-minute case, residual |
| group returns non-OK | old code had no strategy fault path | P/PV not adopted; previous outputs kept; call still returns 0 | ticket rule 5; c3 ticket rules 4-5 | `test_helper_null_args_do_not_write_final`, `test_helper_economic_non_ok_has_no_p` (helper level; unreachable from the coordinator with these adapters) |
| economic IDLE / BAD_CONFIG | n/a | IDLE only when `in->consumer_ctx == NULL`; BAD_CONFIG for NULL args or `periods == NULL && count > 0` | port enum comment; adapter precondition; not reachable from the coordinator (`ctx` always set, the entry rejects NULL+count first) | `test_economic_no_context_idle`, `test_economic_cfg_is_not_context`, `test_economic_bad_config` |
| anti-rev missing desired P | n/a | BAD_CONFIG | LIMIT role needs `desired` (contract §4.7); the group only calls it with the economic P | `test_anti_rev_bad_config` |
| `is_anti_reverse_active` / `is_demand_shaving_active` writes | coordinator body | adapter with `self = coord` | parity of values; state ownership unchanged (flags and PID still in the coordinator) | all existing coordinator tests below |

No difference in any asserted numeric output. All six related test binaries
pass unchanged on the green commit.

## Independent derivation from the spec (not from the new code)

Baseline anti-reverse formula at `a54119e3:...coordinator.c:168-190`, copied
unchanged into the LIMIT adapter: `dt = 0.1`; `e = deadband - grid`;
`I += e*dt` clamped +-500; `D = (e - prev)/dt`; `pid = kp*e + ki*I + kd*D`;
if `pid < e` use `e`; below the SOC ceiling `P = desired - pid`.

1. `grid = -20`, deadband 5, defaults `kp=1, ki=0.2, kd=0.05`, first tick,
   `desired = 100`: `e = 25`; `I = 25*0.1 = 2.5`;
   `D = (25-0)/0.1 = 250`; `pid = 25 + 0.2*2.5 + 0.05*250 = 38 >= 25`;
   `P = 100 - 38 = 62`.
2. Same tick at `soc = 96 >= 95`: P stays 100; surplus `= 5 - (-20) = 25`;
   `pv_limit = 200 - 25 = 175`.
3. Demand LIMIT with no periods, `load = 550`, `limit = 400`, `soc = 75`:
   `raw = max(550, 0) - 400 = 150`; `soc > floor 10` so P = 150 and
   `demand_active` is true.
4. Group matrix: economic OK (+100) -> anti-rev LIMIT receives
   `desired = 100`; `grid=100` passes 100 through, `grid=-20/soc=60` gives 62,
   `grid=-20/soc=96` gives P 100 + PV 175; the PF slot is NULL so the Q bit
   and `pcs_q_kvar` stay 0.

Raw run matches all four (`strategies-direct.log`):

```
economic minute=720 soc=75.0 load=550.0 -> rc=0 P=150.000000 mask=0x1 reason=td:demand-discharge
anti-rev grid=-20.0 soc=60.0 pv=0.0 desired=100.0 -> rc=0 P=62.000000 pv_limit=0.000000 mask=0x1 active=1
anti-rev grid=-20.0 soc=96.0 pv=200.0 desired=100.0 -> rc=0 P=100.000000 pv_limit=175.000000 mask=0x5 active=1
matrix[0] grid=100.0 soc=50.0 pv=0.0 -> rc=0 P=100.000000 mask=0x1 pv_limit=0.000000
matrix[1] grid=-20.0 soc=60.0 pv=0.0 -> rc=0 P=62.000000 mask=0x1 pv_limit=0.000000
matrix[2] grid=-20.0 soc=96.0 pv=200.0 -> rc=0 P=100.000000 mask=0x5 pv_limit=175.000000
```

## Red run (tests committed before the implementation)

```
cmake --build build --target test_iems_coordinator_strategies -j4   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_coordinator_strategies' --output-on-failure          # rc=8
```

Raw (`/tmp/p5-03b-c4-verify/red.log`): 17 tests, 15 failed. Every adapter and
helper test fails against the NULL/BAD_CONFIG stubs, starting with

```
[ RUN      ] test_economic_tou_target
[  ERROR   ] --- (nil) == (nil)
[   LINE   ] --- .../tests/test_iems_coordinator_strategies.c:82: error: Failure!
```

The two red-commit passes are expected: `test_helper_null_args_do_not_write_final`
(the stub already refuses NULL without writing) and
`test_coordinator_invalid_clock_no_period` (the pre-migration coordinator
already treats an invalid clock as no period, so this parity pin is green on
the baseline).

## Green run (implementation)

```
cmake --build build --target test_iems_coordinator_strategies test_iems_tou_demand \
  test_iems_business_engines test_iems_energy_strategy test_iems_coordinator_settings \
  test_iems_strategy_group -j4                                       # rc=0, 0 warnings
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_coordinator_strategies|test_iems_tou_demand|test_iems_business_engines|test_iems_energy_strategy|test_iems_coordinator_settings|test_iems_strategy_group' \
  --output-on-failure                                                # rc=0
```

Raw (`/tmp/p5-03b-c4-verify/green-focused.log`):

```
1/6 Test #132: test_iems_business_engines .........   Passed
2/6 Test #135: test_iems_tou_demand ...............   Passed
3/6 Test #136: test_iems_coordinator_settings .....   Passed
4/6 Test #143: test_iems_strategy_group ...........   Passed
5/6 Test #144: test_iems_coordinator_strategies ...   Passed
6/6 Test #287: test_iems_energy_strategy ..........   Passed
100% tests passed, 0 tests failed out of 6
```

Direct binary counts (all rc=0, `*-direct.log`):

```
test_iems_coordinator_strategies: tests: 17 test(s) run, 17 PASSED
test_iems_tou_demand:            tests: 22 test(s) run
test_iems_business_engines:      tests: 3 test(s) run
test_iems_energy_strategy:       tests: 4 test(s) run
test_iems_coordinator_settings:  tests: 8 test(s) run
test_iems_strategy_group:        tests: 12 test(s) run
```

Existing coordinator expectations were not edited; the only test-file change
after red is a fixture line in `test_economic_demand_limit` setting the
snapshot `demand_limit_kw` to the coordinator's 400 (the adapter correctly
reads the port's limits snapshot; the fixture had left the default 500).

## A5 deletion proof

```
$ grep -rn 'iems_td_evaluate' cmd/iems --include='*.c'
cmd/iems/iems_tou_demand.c:151: iems_td_decision_t iems_td_evaluate(...)
cmd/iems/iems_coordinator_strategies.c:104: iems_td_decision_t decision = iems_td_evaluate(...)

$ grep -rn 'pid_integral' cmd/iems --include='*.c'
cmd/iems/iems_microgrid_coordinator.c:31:    coord->pid_integral = 0.0;   /* reset_pid only */
cmd/iems/iems_coordinator_strategies.c:140-167: PID update/decay
```

`is_anti_reverse_active` is written only at
`iems_coordinator_strategies.c:138` and `:164`; the coordinator body has no
second P decision.

## Guards (A7)

At the green commit, from the worktree root:

```
python3 ci/scripts/check_no_dynamic_memory.py --root .   # rc=0, ✅ No new violations
python3 ci/scripts/check_stack_usage.py --root .         # rc=0, ✅ No new violations
python3 ci/scripts/check_alloc_null.py --root .          # rc=0, ✅ No violations
python3 ci/scripts/check_component_boundary.py --root .  # rc=0, ✅ clean
python3 ci/scripts/check_plane_isolation.py --root .     # rc=0, ✅ No new violations
```

Logs: `/tmp/p5-03b-c4-verify/guard-check_*.log`.

## Mutations (A6)

Each was applied to the committed green tree, built, run against
`test_iems_coordinator_strategies`, then reverted with `git checkout --`; the
restored tree was rebuilt and rerun (`mutation-restored.log`, 6/6, rc=0).

| # | mutation | red test(s) | ctest rc | log |
| --- | --- | --- | --- | --- |
| a | helper calls `iems_strategy_group_step` twice | `test_helper_one_group_call` (2 != 1), `test_helper_economic_non_ok_has_no_p` | 8 | `mutation-a.log` |
| b | helper ignores the group return code (returns OK) | `test_helper_economic_non_ok_has_no_p` (IDLE lost) | 8 | `mutation-b.log` |
| c | anti-rev LIMIT bypassed (`P = desired`, no `pid_out`) | `test_anti_rev_charges_below_ceiling` (100 != 62), `test_anti_rev_decays_when_idle_then_recharges`, `test_group_matrix_real_adapters` | 8 | `mutation-c.log` |
| d | `PV_LIMIT` bit dropped on the curtail path | `test_anti_rev_curtails_pv_at_ceiling` (1 != 5), `test_group_matrix_real_adapters` | 8 | `mutation-d.log` |

Restore: `/tmp/p5-03b-c4-verify/mutation-restored.log` -> `100% tests passed,
0 tests failed out of 6`.

## Deviations and residuals

- Diff size: the code/test diff `a54119e3..88dd954` is 6 files, +867/-58 (the
  final tip adds the verify.md replacement: 7 files, +1067/-294). The ticket
  expected <450. Production code is about 370 lines; the new test file is 552
  lines with 17 cases (prior slices' test files are ~615 lines). No production
  scope was added to reach this size.
- SOC slot is NULL: the coordinator has no `iems_soc_keep_state_t`/config, and
  SOC bounds already gate inside `iems_td_evaluate`. A second SOC decision
  would be a second source. Residual until P5-03c SOC keep has a real config
  source.
- PF slot is NULL; Q is never written here (separate PF slice).
- The coordinator-path group-non-OK branch is defensive and unreachable with
  these two adapters (economic BAD_CONFIG is rejected by the entry before the
  group; anti-rev always receives a valid desired P). The helper-level discard
  is pinned; a coordinator-level fault injection would need a new seam, which
  rule 7 forbids.
- Sub-minute `evaluate_cycle_periods` boundaries pass through the consumer_ctx
  unchanged, but no sub-minute test was added (existing callers are
  minute-aligned).
- The adapters are module-static singletons whose `self` is refreshed by each
  constructor call; the product runs one coordinator on one thread. This is
  documented in the header, not enforced.
- Non-finite samples are not rejected by the economic adapter, matching the
  pre-migration behavior (which also had no finiteness guard); the ticket's
  "all values finite" invariant therefore holds for finite inputs only.
- No v3 trace comparison (P0-04a still blocked); anti-reverse parity is
  against the pre-migration EdgeC formula, which this slice moved verbatim.

## Fix round 2026-11-28: typed consumer context instead of the cfg type pun

The first version passed `iems_coordinator_strategy_ctx_t` through
`iems_strategy_input_t.cfg` with the port cfg as its first member and cast it
back in the economic adapter. That works today because the SOC/PF slots are
NULL, but it lies about the field's type: any future strategy reading `cfg`
would see a zeroed fake config, and passing a real config to the adapter would
read past it. Added an explicit `const void *consumer_ctx` field to the port
input (documented as consumer-owned and opaque), set by the coordinator and
read by the adapter. `in->cfg` stays NULL; the ctx struct no longer contains a
fake cfg prefix.

Parity: the full adapter/helper suite passes unchanged, plus a new
`test_economic_cfg_is_not_context` that sets `in.cfg` to garbage and asserts
the result is still driven by `consumer_ctx` (OK with the ctx, IDLE with
consumer_ctx NULL). No numeric behavior differs.

Build/test: focused targets rc=0, full iems suite run per the log under
`/tmp/p5-03b-c4-verify/full-iems-*.log`. Five guards re-run on the final tree.
