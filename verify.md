# P5-03c slice EV-phase verify: pure INACTIVE<->ACTIVE composer (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-phase/wt`, branch `worktree-P5-03c-ev-phase`,
base `integration-night-2026-11-27` `8d48e170`. Not pushed, not merged.

- Red commit `9e8737cf` (`9e8737cf`): header, stub, A1-A8 tests, both CMake
  registrations. All eight tests fail.
- Green commit `3bbc9536` (`3bbc9536`): phase dispatch implementation; 8/8
  green, 10k property 0 violations.
- Correction commit `fa58f224` (`fa58f224`): ticket correction, phase cfg
  carries only overload enter/recover delays and each ACTIVE tick derives the
  overload threshold from the shared input threshold. 8/8 green again.
  This verify file is the commit after it.

## Goal

Compose the three already-migrated pure EV modules into one per-tick entry
that mirrors the v3 `ChargingPilesControl_PilesHandler` switch
(`src/ems/strategy/strategy_chargingpile.c:610-813`): INACTIVE ticks evaluate
only `iems_ev_trigger` and enter ACTIVE on TRIGGERED; ACTIVE ticks evaluate
`iems_ev_overload` then `iems_ev_active` and return to INACTIVE on
`to_inactive`. No adjustment rule is duplicated; thresholds, clamps, delays,
latches and exit detection stay in the submodules.

## Corrected cfg shape (coordinator correction, rule 1/4/5)

```c
typedef struct {
    iems_ev_trigger_cfg_t trigger_cfg;
    iems_ev_active_cfg_t active_cfg;
    uint64_t overload_enter_delay_ms;   /* 3000 in v3 */
    uint64_t overload_recover_delay_ms; /* 5000 in v3 */
} iems_ev_phase_cfg_t;
```

There is no separate overload threshold. On every ACTIVE tick the composer
builds `iems_ev_overload_cfg_t{grid_threshold_kw = in->grid_threshold_kw,
enter_delay_ms, recover_delay_ms}`, so one input threshold feeds trigger,
overload and active and they cannot drift. A3-shared-thr pins this with
threshold 1100, grid 1050: overload stays OK and the trigger target is
`floor((1100-1050)*1) = 50`. Mutation e below shows the test goes red if the
overload cfg hardcodes 1000.

## Live v3 anchors

- `:659-812` switch on `piles_manager->active`.
- `:661-688` INACTIVE arm: 1 kW presence gate, 2 s trigger latch, initial
  target `floor((threshold-grid)*ratio)` capped to max, idle minimum.
- `:697-720` ACTIVE overload check first; overload branch breaks before exit.
- `:722-781` up/down/deadband arms.
- `:783-797` exit latch at `cp <= 1.0`, 10 s, target min.
- `:813` unconditional `prev_target_power = target_power` (the entry tick
  seeds `active.prev_target_kw`).
- Overload latch `:560-608`; v3 static `overload_flag` is not migrated.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-phase/wt`. Build parallelism is
`-j2` instead of `-j$(nproc)` because four cores are shared by parallel night
agents. Logs are under `/tmp/p5-03c-ev-phase-verify/`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# configure rc=0 (configure.log)
cmake --build build --target test_iems_ev_phase -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R '^test_iems_ev_phase$' --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_phase

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

### Red first (`9e8737cf`, stub keeps phase/state and returns a zero decision)

Build rc=0, direct run rc=8, focused ctest rc=8:

```
[==========] tests: 8 test(s) run.
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 8 test(s), listed below:
 8 FAILED TEST(S)
```

Raw: `red-build.log`, `red-direct.log`, `red-ctest.log`.

### Green (`3bbc9536`, re-confirmed at `fa58f224` after the cfg correction)

Build rc=0, direct run rc=0, focused ctest rc=0:

```
1/1 Test #155: test_iems_ev_phase ...............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

Direct run prints every deterministic tick and the property summary:

```
A2-fire in={cp=1.500 cp_max=500.000 grid=800.000 thr=1000.000 max_grid=850.000 bess=0 gstable=0 now=3000} prev phase=0 trig={a=0 t=1 since=1000} ovl={l=0 since=0 a=0 last=0} act={prev=0.000 up=0/0 down=0/0 stable=0/0 exit=0/0} -> status=0 phase=1 target=200.000 inactive=0 reasons={t=2 a=0 o=0} next phase=1 trig={a=0 t=0 since=1000} ovl={l=0 since=0 a=0 last=0} act={prev=200.000 up=0/0 down=0/0 stable=0/0 exit=0/0}
A3-ovl-fires in={cp=100.000 cp_max=500.000 grid=1000.000 thr=1000.000 max_grid=850.000 bess=0 gstable=0 now=4000} prev phase=1 ... ovl={l=1 since=1000 a=0 last=1000} act={prev=200.000 up=0/0 down=1/1000 stable=0/1000 exit=0/0} -> status=0 phase=1 target=50.000 inactive=0 reasons={t=0 a=1 o=2} next ... ovl={l=0 since=1000 a=1 last=4000} act={prev=50.000 up=0/0 down=0/1000 stable=0/4000 exit=0/0}
A3-shared-thr-active in={cp=100.000 cp_max=500.000 grid=1050.000 thr=1100.000 max_grid=850.000 bess=0 gstable=0 now=1000} prev phase=1 ... -> status=0 phase=1 target=200.000 inactive=0 reasons={t=0 a=5 o=0} next ... ovl={l=0 since=0 a=0 last=0}
A4-exit in={cp=1.000 cp_max=500.000 grid=800.000 thr=1000.000 max_grid=850.000 bess=0 gstable=0 now=11000} prev phase=1 ... ovl={l=0 since=0 a=0 last=0} act={prev=200.000 up=0/0 down=1/1000 stable=0/1000 exit=1/1000} -> status=0 phase=0 target=16.000 inactive=1 reasons={t=0 a=7 o=0} next phase=0 trig={a=0 t=0 since=0} ovl={l=0 since=0 a=0 last=0} act={prev=0.000 up=0/0 down=0/0 stable=0/0 exit=0/0}
A5-inactive in={cp=1.500 cp_max=500.000 grid=1050.000 thr=1000.000 max_grid=850.000 bess=0 gstable=0 now=1000} prev phase=0 trig={a=0 t=0 since=0} ovl={l=1 since=111 a=1 last=222} act={prev=0.000 ...} -> status=0 phase=0 target=0.000 inactive=0 reasons={t=1 a=0 o=0} next phase=0 trig={a=0 t=1 since=1000} ovl={l=1 since=111 a=1 last=222} act={prev=0.000 ...}
A5-active in={cp=1.500 cp_max=500.000 grid=800.000 thr=1000.000 max_grid=850.000 bess=0 gstable=0 now=1000} prev phase=1 trig={a=0 t=0 since=0} ... -> status=0 phase=1 target=200.000 inactive=0 reasons={t=0 a=5 o=0} next phase=1 trig={a=0 t=0 since=0} ...
A5-trigger-tick in={cp=1.500 cp_max=500.000 grid=1050.000 thr=1000.000 max_grid=850.000 bess=0 gstable=0 now=2000} prev phase=0 trig={a=0 t=1 since=0} ovl={l=1 since=111 a=0 last=222} ... -> status=0 phase=1 target=0.000 inactive=0 reasons={t=2 a=0 o=0} next phase=1 trig={a=0 t=0 since=0} ovl={l=1 since=111 a=0 last=222} ...
property: 10000 ticks, inactive=248 active=9752 entries=45 exits=44 bad_config=557 backwards=977 overload_ticks=1467 bess_unstable=2461, 0 violations
[==========] tests: 8 test(s) run.
[  PASSED  ] 8 test(s).
```

Raw: `green-build.log`, `green-direct.log`, `final-ctest.log`.

## Hand-derived expectations (before implementation, not from a run)

| Vector | Derivation | Expected | Observed |
| --- | --- | --- | --- |
| A1 | cp 0 < 1.0 -> IDLE; target is trigger min 16; zero state via NULL | INACTIVE, target 16, IDLE | matches |
| A2 wait | cp 1.5 at 1000 latches since=1000, `1000-1000 < 2000` | WAITING, target 0, trigger true since 1000 | matches |
| A2 entry | `3000-1000 = 2000 >= 2000`; `floor((1000-800)*1) = 200`, cap max 500 -> 200; v3:813 seeds prev_target | ACTIVE, target 200, TRIGGERED, active.prev_target 200, trigger.active cleared | `target=200.000`, prev 200 |
| A3 down | `p_diff = 500-1.5 = 498.5 > reduce 10`, 60 s not elapsed | WAITING_DOWN, target prev 200 | matches |
| A3 up | `p_diff = 103-100.5 = 2.5 < add 5`; after 8 s `floor((1000-800)*1)=200` | UP, target 300.5 | matches |
| A3 stable | `p_diff = 107-100 = 7` in [5,10]; `10000-0 >= 10000` | STABLE, target 150 | matches |
| A3 overload | `grid 1000 >= threshold 1000` latches; 3 s later active; `max(100-floor(850-800),16) = 50` | OVERLOAD reason, target 50, overload active | `target=50.000` |
| A3 overload-exit | v3:719 breaks before exit: cp 1.0 with overload active and a ready exit latch must not exit; `max(1-floor(850-800),16)=16` | phase ACTIVE, target 16, exit latch untouched | matches |
| A3 bess | `adjust_enable = !true || false = false`, p_diff 3 < 5 skipped | DEADBAND, target prev 120, no UP latch | matches |
| A3 shared thr | threshold 1100, grid 1050: overload OK (below), trigger `floor(50*1)=50` | OVERLOAD OK; trigger target 50 | matches |
| A4 exit | exit latch at 1000; `11000-1000 = 10000 >= 10000`; target active min 16 | VEHICLE_GONE, target 16, phase INACTIVE, all sub-states zero | `target=16.000` |
| A4 restart | v3:663 presence is `cp >= 1.0`, so exactly 1.0 gives WAITING/0; IDLE/min needs cp 0.9 | 1.0 -> WAITING target 0; 0.9 -> IDLE target 16 | matches |
| A5 inactive | If overload ran at grid 1050, last_over would be 1000 and reason PENDING (1000-111 = 889 < 3000); observed last_over 222 and reason OK proves it did not run | overload state unchanged, target 0 | `last=222`, reason 0 |
| A5 active | If trigger ran at cp 1.5, it would latch trigger=true since=1000; observed all-zero trigger proves it did not run | trigger state unchanged | `trig={a=0 t=0 since=0}` |
| A6 | Non-finite shared threshold aborts at the overload stage; active stage BAD_CONFIG discards the overload result | BAD_CONFIG, target 0, next_state == input state | matches, field-by-field |
| A7 | Backwards `now < since` blocks trigger/up/down/exit; overload refreshes last_over but blocks enter, and recovery counts from last_over | WAITING_* / no exit / PENDING / RECOVERING | matches |

A8 property: 10000 deterministic ticks with phase switching (45 entries,
44 exits), overload (1467 ticks with an overload reason), BESS-unstable
(2461), backwards clocks (977) and BAD_CONFIG (557, including NaN shared
thresholds). Per tick it asserts: status is OK or BAD_CONFIG; decision phase
equals next_state phase; target finite; BAD_CONFIG keeps phase and every
sub-state with target 0; entry only on TRIGGERED with
`active.prev_target == target` and the rest of active zeroed; INACTIVE
non-entry ticks leave active and overload untouched and IDLE/WAITING targets
match the trigger rule; ACTIVE non-exit ticks leave trigger untouched and an
overload reason maps to the active OVERLOAD arm; exit zeroes all sub-states
and targets the active minimum. 0 violations.

## Guards (A10)

| Guard | rc | Final line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `/tmp/p5-03c-ev-phase-verify/guard-*.log`.

## Mutations (A9 plus the corrected shared threshold)

Each mutation was applied to the committed implementation, built, run red,
then restored with `git checkout -- cmd/iems/iems_ev_phase.c`, rebuilt and
run green (8/8, rc=0).

| # | Mutation | Expected red | Observed red | Red rc | Restored |
| --- | --- | --- | --- | --- | --- |
| a | trigger success leaves phase INACTIVE | A2 | `test_a2_trigger_entry`, A3, A5, A8 | 4 | 8/8 rc=0 |
| b | ACTIVE replaces the overload call with a zero decision | A3 | `test_a3_active_branches`, A7, A8 | 3 | 8/8 rc=0 |
| c | exit keeps trigger/overload/active instead of zeroing | A4 | `test_a4_exit_and_restart`, A8 | 2 | 8/8 rc=0 |
| d | INACTIVE also evaluates overload and writes it back | A5 | `test_a5_phase_isolation`, A8 | 2 | 8/8 rc=0 |
| e | overload cfg hardcodes threshold 1000 instead of the input | shared threshold | `test_a3_active_branches` | 1 | 8/8 rc=0 |

Raw: `/tmp/p5-03c-ev-phase-verify/mutation-{a-no-enter,b-no-overload,
c-no-exit-clear,d-inactive-overload,e-shared-threshold}.log` and the
matching `restore-*-run.log`.

## Deviations, choices and residuals

- Exit-time overload clear is deliberate and documented in the header. v3's
  `overload_flag` is a function-static (`:583-606`) that survives the vehicle
  session, so the next vehicle inherits the previous latch. EdgeC zeroes
  trigger/overload/active on the exit tick to keep sessions independent. The
  trigger and active sub-states are zeroed as well; v3 clears their flags on
  exit/entry (`:672`, `:793`).
- Two fields extend the ticket's literal decision/input shape, both required
  by the composed modules: `input.cp_max_kw` (v3:621 `pcu_power_limit`, the
  active module's `cp_max_kw`) and `decision.status` (the observable
  BAD_CONFIG propagation rule 6 requires; the submodules expose
  status/reason and the decision shape otherwise cannot report the
  all-or-nothing failure). The overload cfg removal is the coordinator's
  corrected ticket, not a deviation.
- Ticket A4 says the tick after exit at cp 1.0 gives min. v3:663's presence
  gate is `>= 1.0`, so exactly 1.0 starts the 2 s wait and gives WAITING/0;
  the IDLE/min restart is asserted with cp 0.9, and the 1.0 boundary is
  pinned as WAITING. One test-side expectation was also corrected at green:
  trigger IDLE clears the flag but keeps `trigger_since_ms` (written only on
  the rising edge per `iems_ev_trigger.h`), so A4 asserts 12000, not 0.
- On the trigger-entry tick, `next_state.trigger` copies the trigger state
  with only its embedded `active` flag cleared; `trigger_since_ms` survives
  and the phase is authoritative. Exit and BAD_CONFIG zero/preserve as
  specified.
- A NULL state is the zero state; phase and sub-state combinations outside
  the composer's own outputs are not normalized. An out-of-range phase is
  BAD_CONFIG with the input state preserved. Reasons are meaningful only
  when status is OK and are zero for stages that did not run.
- Diff is 1059 added lines (header 134, implementation 112, tests 809,
  CMake 4), above the ticket's `<300` expectation; the eight vector groups,
  per-tick logging and the 10k property account for the test size, and no
  gate enforces the number.
- This file replaces the tracked EV-active `verify.md` inherited from
  `8d48e170`, as the task requires this slice's evidence at the worktree
  root; the EV-active evidence remains in git history.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN,
  v3 trace parity, coordinator/app wiring. No submodule was modified.
- AGENTS.md 独立预期: the derivations above were written before the green
  implementation; the verifier should still independently derive at least
  one value (A2 200, A3 50/300.5, A4 16 or A5 222) from the ticket and v3.
