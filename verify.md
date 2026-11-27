# P5-03c PF-fix-A verify: adapter boundary, pacing, disable clearing, gain and Q command

Unit goal. The PF adapter over the pure PF core is brought back to the v3
contract in six places: out-of-range port cfg falls back instead of failing
the tick; the adapter advances the core once per `cfg.cycle_s` and republishes
the held model command between beats; disable and no-output ticks clear the
carried `q_cmd_model`/`q_last_cmd`; an uninitialized gain state behaves like
`iems_pf_gain_state_init()`; every published `q_target_kvar` is the model
command; and the adapter's per-tick bookkeeping is cleared at step entry.

Baseline `58ce5fc6` (`integration-night-2026-11-27`, 44 slices). Worktree
`/tmp/iems-p5-03c-pf-fix-a/wt`, branch `worktree-P5-03c-pf-fix-a`. Not pushed,
not merged, `/home/edge/test-platform` untouched.

## Commits

- Red `114eb096` tests only plus the adapter-owned `stepped`/`last_step_ms`
  fields. Replay of that commit: build rc=0, ctest rc=8, 19 failing cases
  (A1-A6 below).
- Green `3f1dc263` cfg fallbacks, pacing, disable clearing, gain default,
  model-command Q and the header contracts.
- Evidence this file.

Red log: `/tmp/p5-03c-pf-fix-a-verify/ctest-red-commit.log`.

```
1/4 Test #146: test_iems_pf_gain ................***Failed
2/4 Test #150: test_iems_pf_dispatch ............***Failed
3/4 Test #156: test_iems_pf_core ................***Failed
4/4 Test #157: test_iems_pf_strategy ............***Failed
0% tests passed, 4 tests failed out of 4
```

Failing at red: `test_a1_disabled_is_idle`, `test_a1_cfg_fallbacks`,
`test_a2_standby_holds_model_command`, `test_a2_pacing`,
`test_a3_disable_clears_model_command`, `test_a5_hold_gate`,
`test_a6_bad_config_clears_tick_fields`, `test_a8_property_10k`,
`test_disabled`, `test_standby_hold`, `test_enter_running_on_enter`,
`test_in_band_ignored`, `test_fault_entry_tick`, `test_meter_fault`,
`test_q_target_hold_model_command`, `test_q_target_fault_entry_model_command`,
`test_unidentified_gain`, `test_zero_init_equivalence`, `test_property_10k`.

## Acceptance commands and raw results

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_pf_strategy test_iems_pf_core test_iems_pf_gain test_iems_pf_dispatch -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_strategy|test_iems_pf_core|test_iems_pf_gain|test_iems_pf_dispatch' --output-on-failure
```

Configure rc=0, build rc=0. Green ctest (`ctest-green-commit.log`) rc=0:

```
1/4 Test #146: test_iems_pf_gain ................   Passed
2/4 Test #150: test_iems_pf_dispatch ............   Passed
3/4 Test #156: test_iems_pf_core ................   Passed
4/4 Test #157: test_iems_pf_strategy ............   Passed
100% tests passed, 0 tests failed out of 4
```

Direct binaries (`final-test_iems_pf_*.out`): 56 tests total, 0 failed.
gain 11, dispatch 8, core 18, strategy 19.

```
[A9] property 10k: accepted=953 rejected=9047 settled_ticks=731 counterexamples=0
[A8] property 10k: ok=7217 no_capacity=1708 no_dispatch=956 bad_config=119 counterexamples=0
[A10] property 10k: DISABLED=2715 STANDBY=2145 RUNNING=906 FAULT=2712 BAD_CONFIG=1522 counterexamples=0
[A8] property 10k: OK=1521 (hold=290) IDLE=8479 BAD_CONFIG=0 dispatched=109 counterexamples=0
```

## A2 hand calculation (pacing)

Rule: advance when `!stepped`, or `now >= last_step_ms && now - last_step_ms
>= cycle_s*1000`; otherwise hold with reason `pf:hold` and Q = the held model
command.

- `cycle_s=1`, prewarmed STANDBY model 7. t=0: first tick, advance, last=0.
  t=500: 500-0=500 < 1000, hold q=7. t=999: 999 < 1000, hold. t=1000:
  1000 >= 1000, advance, last=1000.
- `cycle_s=2`. t=0: advance, last=0. t=1500: 1500 < 2000, hold. t=2000:
  2000 >= 2000, advance.
- rollback: last=1000, t=500 -> `now < last`, hold, last stays 1000.
- `cycle_s=0 -> fallback 1` and `cycle_s=11 -> fallback 1`: t=1000 advances.
- core DISABLED on a hold beat -> IDLE with no bits.

Observed (`final-test_iems_pf_strategy.out`): `A2-t500/A2-t999 reason=pf:hold
q=7.000`, `A2-t1000 reason=pf:standby`, `A2-cycle2-t1500 reason=pf:hold`,
`A2-cycle2-t2000 reason=pf:standby`, `A2-rollback reason=pf:hold`,
`A2-cycle0-t1000/A2-cycle11-t1000 reason=pf:standby`.

## A3 hand calculation (disable clearing)

RUNNING state with `q_cmd_model = q_last_cmd = 10`, `enabled=false`: the
adapter parks the decision state DISABLED, writes both cycle fields 0, and
returns IDLE with mask 0. Re-enable at the next moving beat: the decision
takes DISABLED -> STANDBY (reason ENABLED); the STANDBY hold publishes
`q_cmd_model = 0`, so the port emits Q=0 / `pf:standby`, never 10. The same
clearing runs for `auto_mode=false`. `reactive_mode=0` reaches the core
DISABLED branch (reason NO_OUTPUT), which clears both fields; the adapter
then returns IDLE.

Observed: `A3-disabled result=IDLE mask=0x0`, `A3-reenabled q=0.000
reason=pf:standby core=STANDBY`, `A3-auto-off`, `A3-reactive-0` both IDLE
with the core fields zero.

## A5 hand calculation (Q command = model command)

1. Dispatch, gain 1.5, STANDBY `q_cmd_model=20`, low P:
   `apply_factor(20, 0.5) = 10`; one 50 kVA unit -> pct `10/50*100 = 20`,
   `actual_q = 20/100*50 = 10`; `q_last = 10*1.5 = 15`; published
   `q_target = q_cmd_model = 10`, not 15.
2. Gate HOLD, RUNNING `q_cmd_model=10`, `q_last_cmd=15`, `now_s=102`,
   `hold_since_s=100`, gate hold 3: `102-100 = 2 < 3` -> HOLD; published
   `q_target = 10`, not 15.
3. FAULT entry, STANDBY model 10, `pf=1.2`: entry tick publishes
   `q_target = 10`, committed false, out_count 0. Next tick: the fault ramp
   halves `10 -> 5`, dispatches actual 5, `q_last = 5*1.5 = 7.5`, published
   `q_target = 5`.

Observed: `A5-dispatch q_target=10 q_cmd=10 q_last=15 pct=20`,
`A5-hold verdict=HOLD q_target=10 q_last=15`,
`A5-fault-entry q_target=10 committed=0`, `A5-fault-ramp q_target=5
q_last=7.5`.

## Fallback table (rule 1)

| field | v3 fallback (`strategy_pf_ctrl.c:97-118`) | adapter |
| --- | --- | --- |
| `deadband` | outside `[0.02-1e-6, 0.2+1e-6]` -> 0.02 | `pf_deadband_fallback` |
| `hold_s` | outside `[1, 30]` -> 3 | `pf_hold_fallback` |
| `cycle_s` | outside `[1, 10]` -> 1 | `pf_cycle_fallback` |
| `start_delay_s` | outside `[0, 60]` -> 2 | `pf_start_delay_fallback` (port is unsigned; only `>60` can occur) |
| `p_min_kw` | `<= 0` -> 2.5 | `pf_p_min_fallback` |
| `pf_target` | decision resolve (existing) | not changed |

Non-finite `pf_target`/`deadband`/`p_min_kw` remains BAD_CONFIG (boundary
choice recorded in the ticket). The fallback is applied once in `cfg_update`
and the clamped hold reaches both the safety and gate cfg.

Scenarios: deadband 0.005 / 0.5 with pf 0.99 / 1.0 (no soft backoff vs
over-compensated backoff 7.5), hold 60 / 0 (hold window 2 s), cycle 0 / 11
(pacing at t=1000), p_min 0 (|P|=1 low power -> ramp 7 -> 3.5), start_delay
`UINT32_MAX` / 61 (derived core cfg = 2; behavior is not distinguishable
because the decision module applies the same fallback).

## Mutation table (rule 8 / A8)

Each mutation was applied to a backup copy, built and run, then restored with
`cmp` verification. Logs `/tmp/p5-03c-pf-fix-a-verify/mutation-*.log`.

| # | mutation | red test(s) | rc |
| --- | --- | --- | --- |
| a | pacing throttle removed (`false &&`) | `test_a2_pacing`, `test_a8_property_10k` | 2 |
| b | deadband fallback returns the raw value | `test_a1_cfg_fallbacks` | 1 |
| c | disable path no longer zeroes cycle Q | `test_a1_disabled_is_idle`, `test_a3_disable_clears_model_command`, property | 3 |
| d | unidentified `dispatch_scale` returns 0 | `test_unidentified_gain`, `test_q_avail_clip`, `test_null_gain`, property | 4 |
| e | STANDBY hold publishes `q_last_cmd` | `test_standby_hold`, `test_property_10k` | 2 |
| f | FAULT entry publishes 0 | `test_fault_entry_tick`, `test_meter_fault`, `test_q_target_fault_entry_model_command`, property | 4 |

After restoring, the four targets rebuilt and ctest returned rc=0.

## Guards

All from the ticket command list, run on the green tree:

| guard | rc |
| --- | --- |
| `check_no_dynamic_memory.py` | 0 |
| `check_stack_usage.py` | 0 |
| `check_alloc_null.py` | 0 |
| `check_component_boundary.py` | 0 |
| `check_plane_isolation.py` | 0 |
| `check_open_closed_plugins.py` | 0 |

Logs `/tmp/p5-03c-pf-fix-a-verify/guard-*.log`. `check_open_closed_plugins`
also emitted `[OCP_PLUGIN_GUARD] No new violations`.

## Residuals

- The red commit's test set is final; three expectations were corrected on the
  way to green and are part of that commit: on_enter `q_load = q_pcc +
  q_last_cmd = 40 + 6 = 46`; the core gate-HOLD case needs a local
  `gate.hold_s = 3` because the base fixture disables the gate; the strategy
  property adds deterministic dispatch windows so random disable/reset ticks
  still exercise RUNNING dispatch. The red replay still fails 19 cases.
- `start_delay` and `deadband > 0.2` fallbacks are asserted through the
  derived core cfg where the behavior has no distinguishing input (the
  decision applies the same start-delay fallback; |pf| <= 1 cannot exceed
  0.97 + 0.5).
- Disable parks the decision state DISABLED, matching v3 thread
  `:1052-1058`, but leaves the decision module's private `q_last`; that value
  is never published because the core publishes `cycle.q_cmd_model`.
- `period_ms` stays 1000 metadata; the adapter's pacing uses the port
  `cycle_s`.
- Not run per ticket: full ctest/gates/ASAN; no push.
