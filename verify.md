# P5-03c slice EV-trigger verify: pure live-v3 EV INACTIVE trigger (2026-11-27 night batch)

Branch `worktree-P5-03c-ev-trigger`; base `feat/iems` `58c2998b`.
Red commit `9972a3d2dce581ab7964990b83b85184872a9231` (`9972a3d2`);
green tip `56fa4832d933326d5b70896ff5dd260c5c206c83` (`56fa4832`).
Worktree clean, not pushed, not merged. Build dir inside the worktree.

## Goal

Migrate only the INACTIVE arm of live v3 `strategy_chargingpile.c:648-690`
to a pure `iems_ev_trigger_evaluate(cfg, state, input)`: cp < 1 emits the
minimum limit, cp >= 1 latches a 2 s timer, and expiry emits
`max(min(floor((grid_threshold-grid)*ratio), max_limit), 0)` with active=true.
ratio outside (0,1] clamps to 1.0, a backwards clock holds, and a non-OK
state never mutates the input state. ACTIVE/STABLE, BESS coupling and pile
allocation are later slices.

## Commands

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_trigger -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_trigger' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_trigger
```

`-j2`, not `-j$(nproc)`: four cores are shared by three agents tonight.

## Red first

The red commit adds the contract header, a stub `iems_ev_trigger_evaluate`
returning BAD_CONFIG, the ten behavior tests and both CMake registrations.
Build rc=0; the stub compiles and links, then all ten tests fail:

```
[  FAILED  ] tests: 10 test(s), listed below:
[  FAILED  ] test_idle
[  FAILED  ] test_vehicle_arrival
[  FAILED  ] test_trigger_boundary
[  FAILED  ] test_max_clamp
[  FAILED  ] test_negative_adjust
[  FAILED  ] test_ratio_clamp
[  FAILED  ] test_bad_config
[  FAILED  ] test_clock_backwards
[  FAILED  ] test_cp_drop
[  FAILED  ] test_property_10k
 10 FAILED TEST(S)
```

Direct run rc=10; focused ctest rc=8 (`139 - test_iems_ev_trigger (Failed)`).
Logs: `/tmp/p5-03c-ev-trigger-verify/red-direct.log`,
`/tmp/p5-03c-ev-trigger-verify/red-ctest.log`,
`/tmp/p5-03c-ev-trigger-verify/red-build2.log`.

## Green

At `56fa4832`, build rc=0, direct run rc=0, ctest rc=0:

```
1/1 Test #139: test_iems_ev_trigger .............   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1
```

The direct run prints every deterministic step (A1-A9) and the property
summary:

```
property: 10000 ticks, 288 runs, 288 transitions, idle=772 waiting=698
triggered=288 backwards=610, 0 violations
[  PASSED  ] 10 test(s).
```

Logs: `/tmp/p5-03c-ev-trigger-verify/green-build.log`,
`/tmp/p5-03c-ev-trigger-verify/green-direct.log`,
`/tmp/p5-03c-ev-trigger-verify/green-ctest.log`.

## Independent golden-value derivation (from the spec and v3, not the run)

Config for A3/A5: min=50, max=500, ratio=1.0, delay=2000 ms; the latched
state is `{active=false, trigger=true, trigger_since_ms=1000}`.

- A3 at now=3000 with grid=800, threshold=1000:
  elapsed = 3000-1000 = 2000 >= 2000 -> fire.
  adjust = floor((1000-800)*1.0) = floor(200) = 200.
  target = min(200, 500) = 200; max(200, 0) = 200.
  At now=2999 elapsed = 1999 < 2000 -> WAITING, target 0.
- A5 with grid=1200, threshold=1000:
  adjust = floor((1000-1200)*1.0) = floor(-200) = -200.
  v3's ternary `(adjust > max) ? max : adjust` keeps -200, so v3 would
  command -200 kW. EdgeC's deliberate floor `max(-200, 0)` -> 0.
- A4: floor((1500-900)*1.0) = 600; min(600, 500) = 500.
- A6: in-range 0.5 -> floor(200*0.5)=100; ratios 0, 1.5 and -3 clamp to
  1.0 -> 200.

These values are asserted from the ticket five-column spec; no test value
was copied from implementation output. The verifier can re-derive A3=200 or
A5=0 from the arithmetic above.

## Live v3 mapping (`strategy_chargingpile.c`, INACTIVE segment 648-690)

- v3:663 `if (cp_cur_power >= 1.0)` presence gate.
- v3:665-669 `TriggerFlag = true; TriggerTime = now` latch on the edge.
- v3:670 `now - TriggerTime >= 2000` hard-coded 2 s delay.
- v3:672 clear `TriggerFlag` when firing.
- v3:674 `floor((grid_threshold - grid_power) * ratio)`.
- v3:675 `(adjust_power > max_pile_limit) ? max_pile_limit : adjust_power`.
- v3:676 `active = RUN_STEP_ACTIVE`.
- v3:679-686 else: clear `TriggerFlag`, `target_power = min_pile_limit`.
- v3:644-648 finite ratio outside (0,1] clamps to 1.0 (log only).

The header (`cmd/iems/iems_ev_trigger.h`) records the line anchors, the 2 s
edge, the ratio clamp and the deliberate 0-floor deviation.

## Data shape and design decisions

The public types and function signature are exactly the ticket's data shape.
`IEMS_EV_TRIGGER_DEFAULT_DELAY_MS` is 2000. `state` may be NULL (zero state).
`next_state` always equals the input state on NOT_INACTIVE and BAD_CONFIG
(zero when `state` is NULL); the top-level `active`/`trigger` echo it.
`target_kw` is 0 on those statuses.

- Validation precedes state dispatch, matching v3, which validates ratio
  (644-648) before the switch (659). BAD_CONFIG therefore wins when a state
  is active and the input is invalid.
- `reason` is assigned only for OK statuses; BAD_CONFIG and NOT_INACTIVE
  leave it IDLE (0), the only unassigned value the enum permits. Tests do
  not assert reason there.
- `trigger_since_ms` is written only on the hidden->visible trigger edge and
  is never refreshed. Firing clears the flag but keeps the timestamp (v3
  clears only TriggerFlag); cp < 1 also keeps the timestamp.
- ratio: finite values in (0,1] pass through; every other finite value
  clamps to 1.0; non-finite ratio is BAD_CONFIG per ticket rule 1 (v3 would
  silently clamp +Inf).
- Non-finite cp/grid/threshold is BAD_CONFIG with state unchanged (rule 7).
- Triggered target: `floor` first, cap to `max_limit`, then floor at 0.

## Mutations (4/4 red, each restored green)

Each mutation was applied to `cmd/iems/iems_ev_trigger.c`, the focused target
rebuilt, the direct test and focused ctest run, then the file restored with
`git checkout -- cmd/iems/iems_ev_trigger.c` and the test re-run green
(10/10 passed, rc=0).

| id | mutation | red tests | red rc | restored |
| --- | --- | --- | --- | --- |
| a | ignore the 2 s delay (`if (now >= since)`) | A2 test_vehicle_arrival, A3 test_trigger_boundary, property | direct=3, ctest=8 | 10/10 |
| b | ratio not clamped (`return ratio`) | A6 test_ratio_clamp | direct=1, ctest=8 | 10/10 |
| c | remove `if (target < 0) target = 0` | A5 test_negative_adjust, property | direct=2, ctest=8 | 10/10 |
| d | cp drop does not clear trigger | A9 test_cp_drop, property | direct=2, ctest=8 | 10/10 |

Logs (diff + red output + restored green):
`/tmp/p5-03c-ev-trigger-verify/mutation-a-ignore-delay.log`,
`mutation-b-ratio-clamp.log`, `mutation-c-zero-floor.log`,
`mutation-d-cp-drop.log`, with raw `mutation-*-red.log`,
`mutation-*-ctest.log`, `mutation-*-restore.log`.

## Five guards (rc=0)

```sh
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

```
check_no_dynamic_memory rc=0
✅ [ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
check_stack_usage rc=0
✅ [STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
check_alloc_null rc=0
✅ [ALLOC_NULL_GUARD] No violations.
check_component_boundary rc=0
✅ [COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
check_plane_isolation rc=0
✅ [PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
```

Logs: `/tmp/p5-03c-ev-trigger-verify/guard-*.log`.

## Deviations

- Target floor at 0 is deliberate (ticket rule 5). v3:675 can emit a
  negative target when grid exceeds the threshold; EdgeC emits 0. Header,
  A5 test and this file all state it.
- BAD_CONFIG precedes NOT_INACTIVE when both apply (validation order follows
  v3). The spec does not state this precedence; chosen from v3's order and
  documented in the header.
- `reason` for BAD_CONFIG/NOT_INACTIVE is IDLE (0), unspecified by the spec.
- cp < 1 plus a backwards clock: the cp branch clears the trigger (IDLE,
  target=min) because v3 tests cp at 663 before anything else. Rule 8's
  hold applies only while the vehicle is present. The property initially
  checked rule 8 unconditionally and found 3 such ticks; the test check now
  matches v3's order.
- Non-finite `min_limit_kw`/`max_limit_kw`: rule 1 names only max<min and a
  non-finite ratio. The post-handback fix extended BAD_CONFIG to non-finite
  limits and to a negative `min_limit_kw`, so the [0,max] target bound holds
  for every accepted config (v3's loader produces neither).
- Diff size exceeds the ticket's <350 estimate because the test file covers
  A1-A11, per-step logs and the 10k property. No behavior was left out to hit
  the estimate; see `git diff --numstat feat/iems...HEAD` for the current
  count.

## Residuals

- Out of scope by ticket: ACTIVE/STABLE adjustment, BESS coupling,
  inter-pile allocation, the rest of `PilesHandler`, config parsing, device
  tag I/O, coordinator/app wiring and v3 trace parity (P0-04a).
- Only the focused build/test and the five guards were run; full ctest,
  arch gates, ASAN and fanalyzer were not run per the night-batch rule.
- The property resets the state every 20-50 ticks because active never
  clears; it still evaluates 10,000 ticks (288 runs, 610 backwards ticks,
  0 violations) and checks the per-decision invariants. It prints a summary;
  A1-A9 print every step.
- The module performs no IO, reads no clock and allocates nothing; the
  zero-dynamic-memory guard is clean.

## Post-handback fix (2026-11-27)

- Added non-finite `min_limit_kw`/`max_limit_kw` rejection to `cfg_valid` (ticket rule 1 amended); A7-min-nan/A7-max-inf were red, then green; mutation (drop the check) red, restored green (`fix-red/green`, `mutation-minmax*.log`).
- Recorded the spec readings: BAD_CONFIG validation precedes NOT_INACTIVE (v3 validates before its switch); reason stays IDLE for BAD_CONFIG/NOT_INACTIVE; the clock-regression hold applies only while the vehicle is present (`cp < 1` clears the trigger, v3 checks cp first); the triggered target floors at 0 (deliberate, v3 can emit a negative limit).
- The evidence file is now committed in the worktree; the /tmp copies remain.

## Post-interrogation fix (2026-11-28)

Interrogation found no shipped-behavior defect. It found four rules whose
committed tests let a mutation survive, plus the negative-min invariant hole.
Closed with red tests and a deliberate hardening:

- `cfg_valid` now rejects `min_limit_kw < 0` (BAD_CONFIG). Red first:
  `A7-min<0 ... status=0 target=200` against the expectation BAD_CONFIG.
- A7 pins validation order and reason: `active=true` + bad cfg -> BAD_CONFIG;
  `active=true` + valid cfg -> NOT_INACTIVE with reason IDLE; `max==min`
  accepted.
- A9 pins `cp < 1` clearing the trigger on a backwards clock (IDLE, target
  min, since unchanged).

Green after the fix:

```
A7-active-bad ... status=2 ... reason=0
A7-active ... status=1 target=0.000 ... reason=0
A7-max==min ... status=0 target=50.000 ... reason=2
A7-min<0 ... status=2 ... reason=0
A9-back cp=0.500 ... now=500 ... -> status=0 target=50.000 active=0 trigger=0 reason=0
property: 10000 ticks, 288 runs, 288 transitions, idle=772 waiting=698 triggered=288 backwards=610, 0 violations
[  PASSED  ] 10 test(s).
```

Regression mutations (each red, restored green):

```
skip_validation_when_active  FAILED test_bad_config
not_inactive_reason          FAILED test_bad_config
max_eq_min_rejected          FAILED test_bad_config
accept_negative_min          FAILED test_bad_config
cp_first                     FAILED test_cp_drop
```

Five guards re-run on the fixed tree: all rc=0. Logs under
`/tmp/p5-03c-ev-trigger-verify/fix2-*.log` and `mutation2-*.log`.
