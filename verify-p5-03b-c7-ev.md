# P5-03b c7 verify: EV capacity strategy adapter

Goal: wrap `iems_ev_phase_evaluate` as an `iems_strategy_t` for the group's
DECIDE slot, publishing only `IEMS_STRAT_OUT_EV_LIMIT`, with red-first
evidence against the ticket five-column spec
(`/home/edge/migration/p5-03b-c7-ev-strategy-2026-11-28.md`).

Worktree `/tmp/iems-p5-03b-c7-ev/wt`, branch `worktree-P5-03b-c7-ev`,
base `8f49f4fc` (`integration-night-2026-11-27` tip).

- red commit: `04d752a84bd9872b4287c6b0d6244c5046f5ceb8`
- green commit: `2c5065ed1211e30cacb0cf1f94eb6cb9ef17c2de`
- style commit: `63fc469477b3c6a7167898ecb82ed484ca3855a5` (clang-format only)
- production diff: `cmd/iems/iems_ev_strategy.h` (new, 76 lines),
  `cmd/iems/iems_ev_strategy.c` (new, 79 lines), two CMake registrations.
  Test file `tests/test_iems_ev_strategy.c` (new) is separate.

Note: the base commit already contains an unrelated tracked `verify.md` at the
worktree root (the P5-03c PF-state slice evidence, carried in by the base
merge). This slice's evidence lives in this file instead; the pre-existing
file was not modified.

## Commands and raw output

Configure:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0; build files written to /tmp/iems-p5-03b-c7-ev/wt/build
```

Build and run (red, stub returned BAD_CONFIG for every call):

```sh
cmake --build build --target test_iems_ev_strategy -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_ev_strategy' --output-on-failure
```

Raw tail of `/tmp/p5-03b-c7-ev-verify/red.log`:

```
[==========] tests: 9 test(s) run.
[  FAILED  ] tests: 9 test(s), listed below:
[  FAILED  ] test_a1_disabled
[  FAILED  ] test_a2_no_vehicle
[  FAILED  ] test_a3_trigger
[  FAILED  ] test_a4_active_overload_and_bess
[  FAILED  ] test_a5_mapping
[  FAILED  ] test_a6_only_ev_bit
[  FAILED  ] test_a7_bad_config
[  FAILED  ] test_a8_property_10k
[  FAILED  ] test_a11_group_integration

 9 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
```

Green build rc=0, ctest rc=0. Raw tail of
`/tmp/p5-03b-c7-ev-verify/green-run.log`:

```
[       OK ] test_a11_group_integration
[==========] tests: 9 test(s) run.
[  PASSED  ] 9 test(s).
property: 10000 ticks, ok=1807 idle=8109 bad_config=84 enabled=1891 disabled=8109 overrides=12020 entries=65 exits=64, 0 violations
```

The property generator reaches OK, IDLE, BAD_CONFIG, both enable states,
positive and non-positive overrides, 65 INACTIVE->ACTIVE entries and 64
ACTIVE->INACTIVE exits in 10000 deterministic ticks, 0 violations.

## Independent hand calculations

A2, no vehicle. `cp_current = 0 kW < 1.0 kW` presence gate, so the trigger is
IDLE and `target = trigger_cfg.min_limit_kw = 16 kW`. Expected EV_LIMIT 16.
Observed 16.

A3, trigger entry. `ctx.grid_threshold_kw = 1000`, `grid = 800`,
`trigger_cfg.ratio = 1.0`, `max_limit_kw = 500`, trigger delay 2000 ms.

- tick 1 at 1000 ms: latch `trigger_since_ms = 1000`; elapsed
  `1000 - 1000 = 0 < 2000`, so WAITING and target 0.
- tick 2 at 3000 ms: elapsed `3000 - 1000 = 2000 >= 2000`, so
  `adjust = floor((1000 - 800) * 1.0) = 200`; `200 <= 500` cap, target 200.

Expected EV_LIMIT 0 then 200. Observed 0 then 200, phase ACTIVE,
`active.prev_target_kw = 200`.

A4, overload. `grid_apparent_kw = 1100 >= 1000` with 3000 ms enter delay;
`cp_current = 100`, `max_grid = 850`, `expansion_start = 800`, min 16.
`adjust = floor(850 - 800) = 50`; `target = max(100 - 50, 16) = 50`.
Expected 50. Observed 50, reason `ev:overload`.

A4, BESS/stable. UP delay 8000 ms, `cp_max - cp_current = 499 -> 1 < add 5`.
With `bess_active=true, grid_power_stable=false`, adjustment is disabled and
the target stays at `prev_target = 200`. After stable=true at 30000 ms the UP
latch starts; at 38000 ms `now - up_since = 8000 >= 8000`, so
`adjust = floor((1000 - 800) * 1.0) = 200` and `target = 499 + 200 = 699`.
Expected 200, 200, 699. Observed 200, 200, 699.

A5, override. Context threshold 900, context expansion 700.
Positive override: `u.ev.max_load_kw = 1000`, `grid = 850`, ratio 1 gives
`floor((1000 - 850) * 1.0) = 150` (the retained 900 would give 50).
`u.ev.target_kw = 800` gives overload `max(100 - floor(850 - 800), 16) = 50`
(the retained 700 would give `max(100 - 150, 16) = 16`). Observed 150 and 50.
Non-positive override: `u.ev.max_load_kw = 0` with threshold 900 gives
`floor((900 - 850) * 1.0) = 50`; `u.ev.target_kw = 0` with expansion 700 gives
`max(100 - floor(850 - 700), 16) = max(-50, 16) = 16`. Observed 50 and 16.
Negative `-1/-5` behaves like zero (observed 50).

A6, bit isolation. Every OK case goes through `step_ok`, which asserts
`valid_mask == IEMS_STRAT_OUT_EV_LIMIT` exactly, `pcs_p_kw`, `pcs_q_kvar`,
`pv_limit_kw`, `pf_target` all 0, and `ts_ms == clock.ts_ms`. The 10k property
asserts the same for every tick, including IDLE and BAD_CONFIG ticks
(mask 0).

A11, group. The group at the baseline has no EV field (only `soc_keep`,
`economic`, `anti_rev`, `pf`), so the role-DECIDE adapter is placed in the
group's DECIDE (`economic`) slot with the other slots NULL. Group returns OK,
`final.setpoints.valid_mask == EV_LIMIT`, EV_LIMIT 16 on the idle tick and 200
on the third tick (two-tick trigger), `pcs_p_kw`/`pcs_q_kvar` 0, reason static.
P/Q untouched.

## Mutation table

Each mutation was applied to the green implementation, rebuilt, run with
ctest, then the green file was restored and rebuilt (final rc=0). All logs in
`/tmp/p5-03b-c7-ev-verify/`.

| Mutation | Edit | Failing tests (ctest rc) | Log |
| --- | --- | --- | --- |
| a (A9a) OK writes P bit | `valid_mask = EV_LIMIT \| PCS_P` | a2, a3, a4, a5, a6, a8, a11 (rc=8) | `mutation-a-p-bit.log` |
| b (A9b) disabled still evaluates | `if (!auto_mode)` only | a1, a8 (rc=8) | `mutation-b-disabled-ok.log` |
| c (A9c) ignore `u.ev.enable` | `if (!auto_mode \|\| !ctx->enabled)` | a1, a8 (rc=8) | `mutation-c-ignore-ev-enable.log` |
| d (A9d) no threshold override | `grid_threshold_kw = ctx->grid_threshold_kw` always | a5 (rc=8) | `mutation-d-threshold-not-overridden.log` |

Restored green: build rc=0, ctest rc=0 (`green-restored.log`).

## Guards

Run from the worktree root. All rc=0.

| Guard | rc | Log |
| --- | --- | --- |
| `ci/scripts/check_no_dynamic_memory.py --root .` | 0 | `guard-check_no_dynamic_memory.log` |
| `ci/scripts/check_stack_usage.py --root .` | 0 | `guard-check_stack_usage.log` |
| `ci/scripts/check_alloc_null.py --root .` | 0 | `guard-check_alloc_null.log` |
| `ci/scripts/check_component_boundary.py --root .` | 0 | `guard-check_component_boundary.log` |
| `ci/scripts/check_plane_isolation.py --root .` | 0 | `guard-check_plane_isolation.log` |
| `ci/scripts/check_open_closed_plugins.py --root .` | 0 | `guard-check_open_closed_plugins.log` |

## Deviations from the ticket

1. The baseline `iems_strategy_group_t` has no EV slot. Ticket A11 says "EV
   slot into the group" and the ticket also forbids modifying the group, so
   the DECIDE-role adapter rides the group's DECIDE (`economic`) slot with the
   other slots NULL. The observable result matches the ticket: group final
   EV_LIMIT comes from the adapter and P/Q are unchanged. A dedicated EV slot
   and EV-vs-economic arbitration remain future work; they require a group
   change that this ticket's scope forbids.
2. The ticket data shape has no grid-threshold default, but its rule "u.ev
   fields <= 0 keep the ctx value" and acceptance A3/A5 require one, and
   `iems_ev_phase_cfg_t` has no threshold field (the threshold travels in the
   phase input). `iems_ev_strategy_ctx_t` therefore gains
   `double grid_threshold_kw`, used when `u.ev.max_load_kw <= 0`. The
   expansion default is `ctx->phase_cfg.active_cfg.expansion_start_kw`, which
   already exists.
3. The ticket does not specify the reason on the IDLE paths (`auto_mode` off
   or either enable switch off); the adapter emits the static `"ev:idle"` so
   every output reason comes from the ticket's static set.
4. Not run, per ticket: full ctest, full gates, ASAN, v3 trace parity.

## What the next owner inherits

The adapter is the only place that maps port samples to the EV phase tick.
Threshold/expansion overrides are explicit and tested at both branches
(positive vs non-positive). If the group later gains an EV slot, only the
registration site changes: the strategy object and its output contract stay.
The missing EV slot and the ctx threshold default are the two spec gaps to
close in the port/group tickets before coordinator wiring.
