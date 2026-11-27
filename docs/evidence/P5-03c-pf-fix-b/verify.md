# P5-03c PF-fix-B verify: target-change reset, any-PCS recovery, P-source channel split

Unit goal. A runtime PF target change > 0.001 resets the carried command on the
next core beat and actively publishes 0, so the next beat re-decides on the new
target instead of republishing the stale command. FAULT recovery reads "at
least one PCS usable" (`any_pcs_online`) rather than `all_online`, so one
offline PCS cannot hold PF in FAULT. The group's adopted P source owns only the
P and PV channels; its Q/PF/EV bits and values are stripped before the PF/EV
slots merge.

Baseline `82112d97` (`integration-night-2026-11-27`, 48 slices, PF-fix-A
merged). Worktree `/tmp/iems-p5-03c-pf-fix-b/wt`, branch
`worktree-P5-03c-pf-fix-b`. Not pushed, not merged, `/home/edge/test-platform`
untouched.

## Commits

- Red `c9af7faf`: behavior tests plus the data-shape fields and a no-op
  `iems_pf_core_reset_command` stub so the suite compiles. Replay: build rc=0,
  ctest rc=8, 4 of 5 targets fail.
- Green `8b45ba0b`: core reset body, adapter reset beat and any-PCS input,
  coordinator port field/forwarding/INIT, group strip, header contracts.
- Test `27620227`: DISABLED-core reset path and its header sentence.
- Evidence: this file.

Red ctest (`/tmp/p5-03c-pf-fix-b-verify/ctest-red.log`):

```
1/5 Test #144: test_iems_strategy_group ...........***Failed
2/5 Test #145: test_iems_coordinator_strategies ...***Failed
4/5 Test #156: test_iems_pf_core ..................***Failed
5/5 Test #157: test_iems_pf_strategy ..............***Failed
20% tests passed, 4 tests failed out of 5
```

Failing at red: `test_a1_soc_override`, `test_a2_soc_non_ok`,
`test_a7_pf_whole_mask`, `test_b4_p_source_strips_other_channels` (A4),
`test_c8_online_flags_forwarded` (port any probe), `test_core_reset_command`,
`test_b1_target_reset`, `test_b3_fault_recovery_any_pcs_online`.
`test_b2_non_target_cfg_keeps_state` was green at red: old code never reset, so
the A2 non-target-cfg behavior already held.

## Acceptance commands and raw output

`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`
rc=0 (`/tmp/p5-03c-pf-fix-b-verify-configure.log`).

`cmake --build build --target test_iems_pf_strategy test_iems_pf_core test_iems_strategy_group test_iems_coordinator_strategies test_iems_pf_cycle -j4`
rc=0 (`build-green.log`, `build-restored.log`).

`LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_strategy|test_iems_pf_core|test_iems_strategy_group|test_iems_coordinator_strategies|test_iems_pf_cycle' --output-on-failure`
rc=0 (`ctest-green-final.log`):

```
1/5 Test #144: test_iems_strategy_group ...........   Passed
2/5 Test #145: test_iems_coordinator_strategies ...   Passed
3/5 Test #155: test_iems_pf_cycle .................   Passed
4/5 Test #156: test_iems_pf_core ..................   Passed
5/5 Test #157: test_iems_pf_strategy ..............   Passed
100% tests passed, 0 tests failed out of 5
```

Case counts from the binaries (`test_iems_*.out`): pf_strategy 22, pf_core 19,
strategy_group 20, coordinator_strategies 37, pf_cycle 16 (114 total).

A1 reset and hand calc (`test_iems_pf_strategy.out`):

```
[B1-cache] core=STANDBY result=OK reason=pf:standby q=0.000 mask=0x2 ts=0 dispatched=0
[B1-hold] core=RUNNING result=OK reason=pf:hold q=10.000 mask=0x2 ts=1000 dispatched=0
[B1-reset] core=RUNNING result=OK reason=pf:target-reset q=0.000 mask=0x2 ts=2000 dispatched=0
[B1-redecide] core=RUNNING result=OK reason=pf:running q=0.000 mask=0x2 ts=4000 dispatched=1
```

Setup: RUNNING, q_cmd_model = q_last_cmd = 10, q_cmd_model_prev = 9,
q_pcc_prev_eval = 30, overshoot {1, 5.0}, gain_id_ready true, skip_overshoot
true, plant_gain_id 1.0 / gain_ever_id true / still_count 3 / prev_q 30,
q_load_estimate 7, safety noresp_count 3, cycle_s 2, cfg target 0.97 -> 0.85.
The change arrives on the t=1000 hold beat (`|0.85 - 0.97| = 0.12 > 0.001`), so
that beat still publishes the model command 10 as `pf:hold`. At t=2000 the
reset beat publishes `q=0`, `mask=PCS_Q`, `reason=pf:target-reset`,
committed=false and out_count=0 without writing the per-PCS out array.

Next due beat t=4000, by hand from the spec:

- `q_load_estimate` refreshes to `q_pcc + q_last_cmd = 40 + 0 = 40`.
- target 0.85: `qt = 100 * tan(acos(0.85)) = 61.97`; q=40 is in band, so the
  in-band target is `q_target = 40`.
- gate proceeds (`|q_cmd_model| = 0 <= 0.1` skips the settle gate); ff =
  40 - 40 = 0; q_fb = 1.0 * (40 - 40) * 0.30 = 0; m = 0 / g_use(1.0) = 0;
  the ramp from the reset anchor 0 is 0. Dispatched actual 0, committed,
  out_count 1; station output is q=0 with `pf:running`. The old 10 is never
  republished.

Fallback-equivalence check in the same case: with 0.97 cached, 1.5, 0.5 and
0.79 all resolve to 0.97 and no reset is armed (`pending_target_reset` false,
no `pf:target-reset`).

A DISABLED core consumes a pending reset as IDLE with no bits
(`test_iems_pf_strategy.out`):

```
[B1-disabled-reset] enabled=1 core=DISABLED result=IDLE reason=(none) q=0.000 mask=0x0 ts=2000 dispatched=0
```

A2 non-target cfg (`test_iems_pf_strategy.out`): a due beat under an active
hold after a deadband 0.02 -> 0.03 and hold_s 3 -> 5 reload keeps
q_cmd_model/q_last_cmd/q_cmd_model_prev/q_pcc_prev_eval, gain_id_ready,
skip_overshoot, overshoot, both gate timers and safety noresp_count; reason
`pf:running`, q=10, no dispatch and no reset.

A3 any-PCS FAULT recovery (`test_iems_pf_strategy.out`):

```
[B3-any1-all0] core=STANDBY result=OK reason=pf:standby q=0.000
[B3-any0-all1] core=FAULT result=OK reason=pf:fault q=0.000
```

Port forwarding probe (`test_iems_coordinator_strategies.out`):

```
c8 online false/false/false -> seen 0/0/0
c8 online true/true/true -> seen 1/1/1
c8 online true/false/true -> seen 1/0/1
```

`IEMS_COORDINATOR_CYCLE_PORT_INIT` sets grid_online, all_online and
any_pcs_online true. The old entry (port == NULL) leaves
`system.any_pcs_online = 0`; the default two slots do not read it.

A4 group channel split (`test_iems_strategy_group.out`):

```
B4-eco   seq=E   mask=0x05 p=20.0 q=0.0 pv=10.0 pf=0.00 ev=0.0
B4-slots seq=EQV mask=0x17 p=20.0 q=8.0 pv=10.0 pf=0.00 ev=30.0
B4-soc   seq=SQV mask=0x17 p=50.0 q=12.5 pv=30.0 pf=0.00 ev=30.0
```

A P source that claims P|Q|PV|PF|EV keeps only P|PV (mask 0x05) with P/PV
values; Q/PF/EV values are 0. With PF/EV slots the same vector yields Q=8 and
EV=30 only from the slots; the PF slot's P/PF claims are ignored. SOC override
behaves the same. Three existing group expectations that relied on passthrough
were updated to 0: `test_a1_soc_override` (pf 0.95 -> 0, ev 7 -> 0),
`test_a2_soc_non_ok` (pf 0.97 -> 0, ev 2 -> 0), `test_a7_pf_whole_mask`
(pf 0.90 -> 0, ev 2 -> 0); P/PV, Q from the PF slot and ts/reason unchanged.

Core reset contract (`test_iems_pf_core.out`):

```
[B-reset] cleared command/overshoot/gate/pair flag, kept gain/settle/state/safety
```

## Reset clear/keep scope

Cleared by `iems_pf_core_reset_command`:
`cycle.q_cmd_model`, `cycle.q_last_cmd`, `cycle.q_cmd_model_prev`,
`cycle.q_pcc_prev_eval` (the gain pair sample; v3 :988), `overshoot`
(cross_count, q_need_prev), `gate.hold_since_s`, `gate.settle_since_s`,
`gain_id_ready = false`, `skip_overshoot = false`.

Kept: identified gain `plant_gain_id` / `gain_ever_id`, the settle tracker
(`gain.still_count`, `gain.prev_q`, `gain.have_prev`; v3 keeps
`q_pcc_prev_settle`), `q_load_estimate` (v3 :975 comment), `decision.state`,
and `safety` state (`noresp_count`). NULL state is a no-op.

A DISABLED core still consumes a pending reset (nothing is carried) and keeps
the documented IDLE/no-bits output. Other cfg fields (deadband, hold, cycle,
start_delay, p_min) rebuild the derived cfg without a reset.

## Mutation table (A6)

Each mutation applied to the green tree, focused target rebuilt, test run, then
restored with `git checkout`; `ctest-green-final.log` is the restored run.

| # | Mutation | Log | Red evidence | Restored |
|---|----------|-----|--------------|----------|
| a | target change no longer arms `pending_target_reset` (`false &&`) | `mutation-a-no-reset.log` | `test_b1_target_reset` fails, 0/1 | green |
| b | reset keeps `q_cmd_model` (delete its clear line) | `mutation-b-stale-q.log` | `test_core_reset_command`, `test_b1_target_reset`, `test_a8_property_10k` fail, 0/2 | green |
| c | adapter `pcs_online` reads `all_online` again | `mutation-c-all-online.log` | `test_b3_fault_recovery_any_pcs_online` fails, 0/1 | green |
| d | group strip removed (`(void)0`) | `mutation-d-no-strip.log` | `test_a1_soc_override`, `test_a2_soc_non_ok`, `test_a7_pf_whole_mask`, `test_b4_p_source_strips_other_channels` fail, 0/1 | green |

All four mutation logs are under `/tmp/p5-03c-pf-fix-b-verify/`.

## Guards (A7)

| Check | rc | Log |
|-------|----|-----|
| `python3 ci/scripts/check_no_dynamic_memory.py --root .` | 0 | `guard-check_no_dynamic_memory.log` |
| `python3 ci/scripts/check_stack_usage.py --root .` | 0 | `guard-check_stack_usage.log` |
| `python3 ci/scripts/check_alloc_null.py --root .` | 0 | `guard-check_alloc_null.log` |
| `python3 ci/scripts/check_component_boundary.py --root .` | 0 | `guard-check_component_boundary.log` |
| `python3 ci/scripts/check_plane_isolation.py --root .` | 0 | `guard-check_plane_isolation.log` |
| `python3 ci/scripts/check_open_closed_plugins.py --root .` | 0 | `guard-check_open_closed_plugins.log` |

## Non-goals honored

No STANDBY over-compensation/gain-identification/5 s backoff work (fix-C), no
change to the fix-A pacing/fallback/gain semantics, no EV/coordinator field
changes beyond the new `any_pcs_online`, no IO/clock/global/allocation added,
no v3 trace replay, no AGENTS.md change. Full ctest, gates and ASAN were not
run, per the ticket.

Residual: the reset also applies while the carried state is FAULT (target
change during a fault resets the ramp anchor and publishes 0 that beat); the
next beat runs the normal fault recovery. The ticket does not restrict the
reset by state, and the FAULT ramp still reaches zero first.
