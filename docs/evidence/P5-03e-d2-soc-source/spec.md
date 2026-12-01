# P5-03e-D2 Five-Column Spec: SOC 98/5 single source

Baseline main `09cb2384`. Ticket
`/home/power/worktrees/migration/iems-followup-wbs-2026-11-30.md` §7
(`SOC 98/5 单一来源（P5-03e-D2）`). W1 table in
`/home/power/worktrees/migration/w1-specs-2026-12-01.md`.

## 1. 业务规则 (Business Rules)

- The node dispatch execution clamp is defense in depth, not a second SOC
  policy. It reads the discharge floor and charge ceiling from the coordinator's
  global SOC bounds through `iems_coordinator_get_soc_bounds`; it owns no SOC
  threshold of its own.
- Charging (`permitted_kw < 0`) is set to `0` when the BMS system average SOC
  is greater than or equal to the coordinator charge ceiling (`soc_max_pct`).
  Discharging (`permitted_kw > 0`) is set to `0` when the SOC is less than or
  equal to the coordinator discharge floor (`soc_min_pct`). Equality is
  inclusive on both sides, matching the previous behavior.
- A failed bounds read fails closed: the dispatch target becomes `0`, an ERROR
  line is logged, and no hardcoded bound is used as a fallback.
- The coordinator bounds stay the only configurable SOC source: boot applies
  the `ems_cfg.json` `SOCmax`/`SOCmin` keys through
  `iems_coordinator_apply_soc_bounds` (c14), and the node clamp follows those
  values on every dispatch. No new setter is introduced.
- Defaults are the coordinator's existing c14 defaults, `SOCmin=10.0` and
  `SOCmax=95.0`; this slice does not change them. Normal-range dispatch,
  BMS derating, the fire/watchdog ladders, the multi-PCS split, the PCS
  controller direction clamp, the 8005 single sink and shadow publisher, and
  the 8005 -500..500 kW tag contract are unchanged.
- The threshold change in the 95..98 charge range and the 5..10 discharge range
  is the intended bug fix recorded in WBS §3.3 ("当前允许配置策略本应停下的
  95 到 98 充电"). The old node literal allowed charge up to 98 while the site
  policy stopped at 95, and discharge down to 5 while the policy stopped at 10.
- v3 evidence: v3 has one configurable SOC source, `SOCmax`/`SOCmin`, gated by
  `EnProtectDOD` and enforced per cabinet by BMS protection
  (`micro_dev_model.c:1762-1810,2726-2733,5653-5666`). v3 has no 98/5 dispatch
  literal; 98.0 is a PV derating lookup threshold
  (`microgridtopology_ac.c:2523-2535`).
- `EnProtectDOD` divergence: v3 gates the bounds with `EnProtectDOD`; EdgeC
  `iems_coordinator_apply_soc_bounds` does not gate and this slice keeps that
  behavior (bounds are always retained). Changing the gating would change
  default behavior and needs its own decision; it is not decided true here.

## 2. 不变量 (Invariants)

- The product path has no SOC 98.0 or 5.0 literal. `cmd/iems/iems_node.c` has
  no `98.0` and no `5.0` token, so `rg` over the product sources finds none.
- SOC bounds have exactly one source: the coordinator's `soc_min_pct` /
  `soc_max_pct` pair. The node stores no copy and exposes no setter.
- Changing the coordinator bounds changes the node clamp with no code change.
- With the default coordinator bounds the clamp is 10/95; with the v3 site
  configuration it is 5/95; with any legal setter value it is that value.
- Existing behavior outside the clamp is unchanged: one execution sink and one
  8005 shadow publisher, `write_enable` default false, shadow mode denial,
  watchdog/fire/BMS ladders, deadband/heartbeat, and the ±500 kW tag contract.

## 3. 可观测输出 (Observable Outputs)

- `iems_node_dispatch_power` `out_actual_kw` and the PCS controller
  `current_active_kw` after a clamped or allowed command.
- `iems_node_apply_pcs_command` result, the fake execution port value, and the
  8005 shadow value for a strategy command under a given SOC and bound pair.
- The fail-closed ERROR log line from the node dispatch path (defense in depth;
  not reachable through the public API with an initialized embedded
  coordinator).
- The source scan over `cmd/iems/iems_node.c` for `98.0` and `5.0`.
- Focused test return codes and the mutation table.

## 4. 验收判据 (Acceptance Criteria)

- Default coordinator bounds 10/95: SOC 96 charge command gives 0 kW; SOC 94
  gives -100 kW; SOC 9 discharge gives 0 kW; SOC 11 gives +100 kW.
- Config-applied v3 site pair 5/95 (the WBS §7 examples): SOC 96 charge gives
  0; SOC 94 gives -100; SOC 4 discharge gives 0; SOC 6 gives +100.
- Config-applied pair 95/10: SOC 96 charge gives 0; SOC 94 gives -100; SOC 4
  discharge gives 0; SOC 11 gives +100. The WBS example "SOC 6 通过" cannot hold
  under a 10 floor (6 <= 10); the rule-derived value 11 is used, and the 5/95
  case above reproduces the 4/6 example. Recorded as a WBS inconsistency.
- Setter pair 20/80: SOC 81 charge gives 0; SOC 79 gives -100; SOC 19 discharge
  gives 0; SOC 21 gives +100.
- Setter pair 1/99: SOC 98 charge is allowed (-100); SOC 2 discharge is allowed
  (+100).
- The same clamp reaches the 8005 path: with bounds 20/80, SOC 85 charge writes
  0 to the fake execution port and the 8005 shadow; SOC 15 discharge writes 0;
  SOC 79 charge writes -100 to both.
- Existing `test_iems_node_soc_boundaries` (SOC 99 charge 0, discharge 100;
  SOC 3 discharge 0, charge -100) still passes.
- Source scan: `iems_node.c` contains neither `98.0` nor `5.0`.
- Mutations: reverting either bound to a literal, swapping the two bounds,
  removing the clamp, and ignoring the getter each turn at least one test red;
  restore returns green. The fail-closed deletion is recorded as an equivalent
  mutant because the embedded coordinator makes the getter failure unreachable.

## 5. 非目标 (Non-Goals)

- BMS SOC estimation, the four-point SOC convergence (H3), and the stream
  95/10 limits.
- A new SOC setter, a new SOC algorithm, or a new config key.
- Changing the coordinator defaults or the c14 apply/gate semantics.
- Changing `EnProtectDOD` gating (recorded divergence only).
- Changing the 8005 tag contract, the execution sink, the shadow publisher,
  the multi-PCS dispatch, or any non-SOC clamp.
