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
- follow-up commit: `8102d9c27917025fec33c68c986b2548f714cc4e` (A5b, metadata,
  A11 qualification, singleton wording)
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

Follow-up run after A5b and the metadata case, raw tail of
`/tmp/p5-03b-c7-ev-verify/green-followup-run.log`:

```
[ RUN      ] test_a5b_target_retention
[ RUN      ] test_a8_property_10k
property: 10000 ticks, ok=1807 idle=8109 bad_config=84 enabled=1891 disabled=8109 overrides=12020 entries=65 exits=64, 0 violations
[ RUN      ] test_metadata
[ RUN      ] test_a11_group_integration
[  PASSED  ] 11 test(s).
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
Negative `-1/-5` behaves like zero (observed 50). The A5 expansion-retain
vector (expected 16) is not distinguishing because the min clamp gives 16
under either reading, so A5b below pins that branch.

A5b, target retention. Context expansion 700, `max_grid = 100`,
`cp_current = 499`, `cp_max = 500`, apparent 1100, overload enter 3000 ms.
The overload arm computes `adjust = floor(max_grid - expansion_start)`, floors
a negative adjust to 0, and `target = max(cp - adjust, 16)`.

- retained 700: `floor(100 - 700) = -600 -> 0`, target `499 - 0 = 499`.
- `u.ev.target_kw = -100` applied: `floor(100 - (-100)) = 200`, target
  `499 - 200 = 299`.
- `u.ev.target_kw = NAN` applied: `adjust = NAN`, target `NAN`; the active
  stage's finite-target guard returns BAD_CONFIG.

The shipped condition `target_kw > 0` retains for 0, -100 and NaN, so all
three A5b cases expect OK and 499 on the second tick. Observed 499 for all
three. Mutations `!= 0` and NaN-accept go red on this vector (table below).

Metadata: `iems_ev_strategy(&ctx)` returns a non-NULL handle with non-NULL
`ops`/`ops->step`, `self == &ctx`, `kind == IEMS_STRAT_EV_CAPACITY`,
`role == IEMS_STRAT_ROLE_DECIDE`, `period_ms == 500`. Observed as specified.

A6, bit isolation. Every OK case goes through `step_ok`, which asserts
`valid_mask == IEMS_STRAT_OUT_EV_LIMIT` exactly, `pcs_p_kw`, `pcs_q_kvar`,
`pv_limit_kw`, `pf_target` all 0, and `ts_ms == clock.ts_ms`. The 10k property
asserts the same for every tick, including IDLE and BAD_CONFIG ticks
(mask 0).

A11, group. The ticket baseline `8f49f4fc` has no EV field (only `soc_keep`,
`economic`, `anti_rev`, `pf`), so the role-DECIDE adapter is placed in the
group's DECIDE (`economic`) slot with the other slots NULL. This proves only
one-slot bit pass-through: group returns OK,
`final.setpoints.valid_mask == EV_LIMIT`, EV_LIMIT 16 on the idle tick and 200
on the third tick (two-tick trigger), `pcs_p_kw`/`pcs_q_kvar` 0, reason static,
P/Q untouched. It does not prove arbitration: in a real group with soc_keep or
anti_rev present, the DECIDE slot is the P channel and the EV-only output can
be enveloped or discarded (a SOC override skips it; an anti-rev OK reply
replaces it). The EV slot added on the integration branch after this baseline
is the production home; wiring it is a follow-up, not part of this ticket.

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
| e target override `!= 0` | `u.ev.target_kw != 0.0` | a5b (rc=8; -100 applies 299, NaN applies BAD) | `mutation-e-target-nonzero.log` |
| f NaN accepted as override | `!(u.ev.target_kw <= 0.0)` | a5b (rc=8; NaN applies, active BAD_CONFIG) | `mutation-f-target-nan-accept.log` |
| g wrong role | `role = IEMS_STRAT_ROLE_LIMIT` | metadata (rc=8) | `mutation-g-role-limit.log` |
| h wrong period | `period_ms = 100u` | metadata (rc=8) | `mutation-h-period-100.log` |

Restored green after the first four: build rc=0, ctest rc=0
(`green-restored.log`). Restored green after the follow-up four: build rc=0,
ctest rc=0 (`green-followup-restored.log`).

## Guards

Run from the worktree root. All rc=0.

| Guard | rc | Log |
| --- | --- | --- |
| `ci/scripts/check_no_dynamic_memory.py --root .` | 0 | `guard-followup-check_no_dynamic_memory.log` |
| `ci/scripts/check_stack_usage.py --root .` | 0 | `guard-followup-check_stack_usage.log` |
| `ci/scripts/check_alloc_null.py --root .` | 0 | `guard-followup-check_alloc_null.log` |
| `ci/scripts/check_component_boundary.py --root .` | 0 | `guard-followup-check_component_boundary.log` |
| `ci/scripts/check_plane_isolation.py --root .` | 0 | `guard-followup-check_plane_isolation.log` |
| `ci/scripts/check_open_closed_plugins.py --root .` | 0 | `guard-followup-check_open_closed_plugins.log` |

Rerun on the follow-up tree. All rc=0; logs are `guard-followup-*.log`
(the earlier `guard-*.log` set also passed on the pre-follow-up tree).

## Deviations from the ticket

1. Group slot. The ticket baseline `8f49f4fc` has no EV slot, and the ticket
   forbids modifying the group. A11 therefore checks one-slot bit pass-through
   through the DECIDE (`economic`) slot; it does not prove arbitration,
   because with `soc_keep`/`anti_rev` present that slot is the P channel and
   can envelope or discard the EV-only output. The EV slot added on the
   integration branch after this baseline is the production home; wiring it is
   a follow-up, not part of this ticket. (An earlier draft of this file
   described a dedicated EV slot as future work requiring a group change; that
   sentence was stale once the integration branch gained the slot.)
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
5. Verify filename. The base commit already tracks an unrelated root
   `verify.md` (P5-03c PF-state evidence carried in by the base merge), so
   this slice writes `verify-p5-03b-c7-ev.md` instead of overwriting it.

## What the next owner inherits

The adapter is the only place that maps port samples to the EV phase tick.
Threshold/expansion overrides are explicit and tested at both branches
(positive vs non-positive, including 0 and NaN). The ctx threshold default is
the one spec addition. When the coordinator is wired, use the integration
branch's EV slot instead of the temporary economic-slot exercise; only the
registration site changes, the strategy object and output contract stay.
