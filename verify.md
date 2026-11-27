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
- Interrogation red `cdc267cc` (`cdc267cc`): adds `in->grid_apparent_kw`, the
  both-direction apparent/active power cases, S21 entry normalization, S23
  configured overload delays, the phase-level exit-latch reset, and the
  corrupt INACTIVE `trigger.active` case. 10/12 pass; apparent-overload and
  corrupt-state fail.
- Interrogation green `d191580d` (`d191580d`): overload samples apparent
  power, corrupt state maps to BAD_CONFIG. 12/12 green, property 0
  violations. This verify file is the commit after it.

The interrogation (2026-11-28, reported by the coordinator) ran a 20k
differential against the three submodules with 0 mismatches; it also found
four test gaps and the apparent-power fidelity loss fixed below.

## Goal

Compose the three already-migrated pure EV modules into one per-tick entry
that mirrors the v3 `ChargingPilesControl_PilesHandler` switch
(`src/ems/strategy/strategy_chargingpile.c:610-813`): INACTIVE ticks evaluate
only `iems_ev_trigger` and enter ACTIVE on TRIGGERED; ACTIVE ticks evaluate
`iems_ev_overload` then `iems_ev_active` and return to INACTIVE on
`to_inactive`. No adjustment rule is duplicated; thresholds, clamps, delays,
latches and exit detection stay in the submodules.

## Corrected cfg and input shape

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
`floor((1100-1050)*1) = 50`.

The input carries both v3 meter fields: `grid_apparent_kw` (v3:570
`appr_power`) feeds only the overload stage, and `grid_kw` (v3:651
`act_power`) feeds the trigger and active stages. A3-app pins both
directions.

## Live v3 anchors

- `:659-812` switch on `piles_manager->active`.
- `:661-688` INACTIVE arm: 1 kW presence gate, 2 s trigger latch, initial
  target `floor((threshold-grid)*ratio)` capped to max, idle minimum.
- `:570` `OverloadCheck` samples `appr_power` (apparent power).
- `:651` the handler samples `act_power` (active power) for the trigger and
  active stages.
- `:697-720` ACTIVE overload check first; overload branch breaks before exit.
- `:722-781` up/down/deadband arms.
- `:783-797` exit latch at `cp <= 1.0`, 10 s, target min; cp > 1.0 clears the
  latch.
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

### Interrogation red (`cdc267cc`, new gap tests before the fixes)

Build rc=0, direct run rc=2, 10/12 pass:

```
A3-app-overload ... apparent 1100, active 800 -> status=0 ... o=0   # expected PENDING
corrupt-inactive ... trigger.active=1 in INACTIVE -> status=0      # expected BAD_CONFIG
[  FAILED  ] test_a3_active_branches
[  FAILED  ] test_corrupt_state_bad_config
 2 FAILED TEST(S)
```

Raw: `interrogate-red-build.log`, `interrogate-red-direct.log`.

### Green (`d191580d`, 12 tests)

Build rc=0, direct run rc=0, focused ctest rc=0:

```
1/1 Test #155: test_iems_ev_phase ...............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

Direct run prints every deterministic tick and the property summary:

```
A2-fire ... -> status=0 phase=1 target=200.000 inactive=0 reasons={t=2 a=0 o=0} next phase=1 trig={a=0 t=0 since=1000} ovl={l=0 since=0 a=0 last=0} act={prev=200.000 up=0/0 down=0/0 stable=0/0 exit=0/0}
S21 in={... now=2000} prev phase=0 trig={a=0 t=1 since=0} act={prev=999.000 up=1/1 down=1/2 stable=1/3 exit=1/4} -> status=0 phase=1 target=200.000 ... next act={prev=200.000 up=0/0 down=0/0 stable=0/0 exit=0/0}
A3-app-overload in={cp=100.000 grid=800.000 thr=1000.000 now=1000} -> status=0 phase=1 target=200.000 reasons={a=5 o=1} next ovl={l=1 since=1000 a=0 last=1000}
A3-app-overload-fire in={grid=800.000 now=4000} -> status=0 phase=1 target=50.000 reasons={a=1 o=2} next ovl={l=0 since=1000 a=1 last=4000}
A3-active-grid-only in={grid=1100.000 thr=1000.000 now=1000} -> status=0 phase=1 target=200.000 reasons={a=5 o=0} next ovl={l=0 since=0 a=0 last=0}
A4-exit ... -> status=0 phase=0 target=16.000 inactive=1 reasons={t=0 a=7 o=0} next phase=0 trig={a=0 t=0 since=0} ovl={l=0 since=0 a=0 last=0} act={prev=0.000 ...}
A4-reset-cp2 in={cp=2.000 now=2000} prev exit=1/1000 -> status=0 phase=1 target=200.000 next exit=0/1000
A4-reset-relatch in={cp=1.000 now=3000} prev exit=0/1000 -> status=0 phase=1 next exit=1/3000
A4-reset-13000 in={cp=1.000 now=13000} -> status=0 phase=0 target=16.000 inactive=1 next act={prev=0.000 ...}
A5-inactive ... ovl={l=1 since=111 a=1 last=222} -> ... next ovl={l=1 since=111 a=1 last=222}
A5-active ... next trig={a=0 t=0 since=0}
S23-enter-1000 in={grid=1000.000 now=2000} prev ovl={l=1 since=1000 a=0 last=1999} -> reasons={a=1 o=2} next ovl={l=0 since=1000 a=1 last=2000}
S23-recover-2000 in={grid=800.000 now=4000} -> reasons={a=5 o=0} next ovl={l=0 since=1000 a=0 last=2000}
corrupt-inactive prev trig={a=1 t=0 since=3000} ovl={l=1 since=7 a=1 last=8} -> status=1 phase=0 target=0.000 next identical
property: 10000 ticks, inactive=358 active=9642 entries=51 exits=50 bad_config=537 backwards=1024 overload_ticks=1498 bess_unstable=2454, 0 violations
[==========] tests: 12 test(s) run.
[  PASSED  ] 12 test(s).
```

Raw: `interrogate-green-build.log`, `interrogate-green-direct.log`,
`final-ctest.log`. The earlier 8-test green at `3bbc9536`/`fa58f224` is in
`green-direct.log`.

## Hand-derived expectations (before implementation, not from a run)

| Vector | Derivation | Expected | Observed |
| --- | --- | --- | --- |
| A1 | cp 0 < 1.0 -> IDLE; target is trigger min 16; zero state via NULL | INACTIVE, target 16, IDLE | matches |
| A2 wait | cp 1.5 at 1000 latches since=1000, `1000-1000 < 2000` | WAITING, target 0, trigger true since 1000 | matches |
| A2 entry | `3000-1000 = 2000 >= 2000`; `floor((1000-800)*1) = 200`, cap max 500 -> 200; v3:813 seeds prev_target | ACTIVE, target 200, TRIGGERED, active.prev_target 200, trigger.active cleared | `target=200.000`, prev 200 |
| S21 | Dirty active {prev 999, up 1/1, down 1/2, stable 1/3, exit 1/4} at an entry tick: only v3:813 prev_target write survives | next active exactly `{prev=200}` | `up=0/0 down=0/0 stable=0/0 exit=0/0` |
| A3 down | `p_diff = 500-1.5 = 498.5 > reduce 10`, 60 s not elapsed | WAITING_DOWN, target prev 200 | matches |
| A3 up | `p_diff = 103-100.5 = 2.5 < add 5`; after 8 s `floor((1000-800)*1)=200` | UP, target 300.5 | matches |
| A3 stable | `p_diff = 107-100 = 7` in [5,10]; `10000-0 >= 10000` | STABLE, target 150 | matches |
| A3 overload | `grid 1000 >= threshold 1000` latches; 3 s later active; `max(100-floor(850-800),16) = 50` | OVERLOAD reason, target 50, overload active | `target=50.000` |
| A3 overload-exit | v3:719 breaks before exit: cp 1.0 with overload active and a ready exit latch must not exit; `max(1-floor(850-800),16)=16` | phase ACTIVE, target 16, exit latch untouched | matches |
| A3 bess | `adjust_enable = !true || false = false`, p_diff 3 < 5 skipped | DEADBAND, target prev 120, no UP latch | matches |
| A3 shared thr | threshold 1100, grid 1050: overload OK (below), trigger `floor(50*1)=50` | OVERLOAD OK; trigger target 50 | matches |
| A3 apparent | grid_kw 800, apparent 1100, thr 1000: overload sees 1100 -> latch; at 4000 -> ACTIVE; active stage target `max(100-50,16)=50` | PENDING then ACTIVE/OVERLOAD, target 50 | `o=1` then `o=2`, target 50 |
| A3 active-only | grid_kw 1100, apparent 800: overload sees 800 -> no latch; active stage still sees 1100 for its own grid sample | OVERLOAD OK, target prev 200 | `o=0`, overload zero |
| A4 exit | exit latch at 1000; `11000-1000 = 10000 >= 10000`; target active min 16 | VEHICLE_GONE, target 16, phase INACTIVE, all sub-states zero | `target=16.000` |
| A4 restart | v3:663 presence is `cp >= 1.0`, so exactly 1.0 gives WAITING/0; IDLE/min needs cp 0.9 | 1.0 -> WAITING target 0; 0.9 -> IDLE target 16 | matches |
| A4 reset | cp 2.0 at 2000 clears the latch (since stays 1000); cp 1.0 at 3000 relatches with since 3000; `12999-3000 = 9999 < 10000`, `13000-3000 = 10000` | no exit at 12999, exit at 13000 | matches |
| A5 inactive | If overload ran at apparent 1050, last_over would be 1000 and reason PENDING; observed last_over 222 and reason OK proves it did not run | overload state unchanged, target 0 | `last=222`, reason 0 |
| A5 active | If trigger ran at cp 1.5, it would latch trigger=true since=1000; observed all-zero trigger proves it did not run | trigger state unchanged | `trig={a=0 t=0 since=0}` |
| A6 | Trigger/active bad cfg and a non-finite shared threshold all yield BAD_CONFIG with the input state; the valid-threshold/active-bad case shows the overload result is discarded | BAD_CONFIG, target 0, next_state == input state | matches, field-by-field |
| Corrupt | INACTIVE with trigger.active=1 makes iems_ev_trigger return NOT_INACTIVE; rule 6 folds it into BAD_CONFIG with the state preserved | BAD_CONFIG, state identical | matches |
| S23 | enter 1000: latch at 1000 -> PENDING; `1999-1000 = 999 < 1000` PENDING; `2000-1000 = 1000` ACTIVE. recover 2000 from last_over 2000: 1999 RECOVERING, 2000 OK | boundaries at 1000/2000 | matches |
| A7 | Backwards `now < since` blocks trigger/up/down/exit; overload refreshes last_over but blocks enter, and recovery counts from last_over | WAITING_* / no exit / PENDING / RECOVERING | matches |

A8 property: 10000 deterministic ticks with phase switching (51 entries,
50 exits), overload (1498 ticks with an overload reason), BESS-unstable
(2454), backwards clocks (1024) and BAD_CONFIG (537, including NaN shared
thresholds). Apparent power is mostly equal to active power and diverges on
one tick in eight. Per tick it asserts: status is OK or BAD_CONFIG; decision
phase equals next_state phase; target finite; BAD_CONFIG keeps phase and
every sub-state with target 0; entry only on TRIGGERED with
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

Raw: `/tmp/p5-03c-ev-phase-verify/guard-*.log`, re-run on the final tree.

## Mutations

All mutations were applied to the committed implementation, built, run red,
then restored with `git checkout -- <file>`, rebuilt and run green (12/12,
rc=0 on the final tree).

Original round (A9, at `fa58f224`):

| # | Mutation | Expected red | Observed red | Red rc | Restored |
| --- | --- | --- | --- | --- | --- |
| a | trigger success leaves phase INACTIVE | A2 | `test_a2_trigger_entry`, A3, A5, A8 | 4 | 8/8 rc=0 |
| b | ACTIVE replaces the overload call with a zero decision | A3 | `test_a3_active_branches`, A7, A8 | 3 | 8/8 rc=0 |
| c | exit keeps trigger/overload/active instead of zeroing | A4 | `test_a4_exit_and_restart`, A8 | 2 | 8/8 rc=0 |
| d | INACTIVE also evaluates overload and writes it back | A5 | `test_a5_phase_isolation`, A8 | 2 | 8/8 rc=0 |
| e | overload cfg hardcodes threshold 1000 instead of the input | shared threshold | `test_a3_active_branches` | 1 | 8/8 rc=0 |

Interrogation round (at `d191580d`):

| # | Mutation | Expected red | Observed red | Red rc | Restored |
| --- | --- | --- | --- | --- | --- |
| f | overload samples `in->grid_kw` instead of apparent | A3 apparent | `test_a3_active_branches` | 1 | 12/12 rc=0 |
| g | entry does not zero the dirty active sub-state | S21 | `test_s21_entry_normalizes_active` | 1 | 12/12 rc=0 |
| h | overload delays hardcoded 3000/5000 | S23 | `test_s23_overload_delays` | 1 | 12/12 rc=0 |
| i | submodule exit reset (`iems_ev_active.c`) deleted | A4 reset | `test_a4_exit_latch_reset` | 1 | 12/12 rc=0 |
| j | trigger NOT_INACTIVE accepted as OK | corrupt state | `test_corrupt_state_bad_config` | 1 | 12/12 rc=0 |

Raw: `/tmp/p5-03c-ev-phase-verify/mutation-{a-no-enter,b-no-overload,
c-no-exit-clear,d-inactive-overload,e-shared-threshold,
f-overload-active-power,g-entry-dirty,h-hardcoded-delays,
i-exit-reset-deleted,j-corrupt-accepted}.log` and the matching
`restore-*-run.log`.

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
  all-or-nothing failure). `input.grid_apparent_kw` and the delay-only
  overload cfg are part of the corrected ticket, not extensions.
- An INACTIVE phase whose trigger sub-state has active=true is corrupt. The
  trigger module reports NOT_INACTIVE, and the composer folds that into
  BAD_CONFIG with the state preserved, per the interrogated rule-6 reading.
  Such a state can never be produced by the composer's own outputs.
- The A6 non-finite-threshold case pins the all-or-nothing rule, not the
  stage call order: trigger, overload and active all reject the same sample,
  so the interface cannot prove which stage aborted first. The
  valid-threshold/active-bad case does show the overload result is discarded.
- Ticket A4 now matches v3:663's presence gate `cp >= 1.0`, so exactly 1.0
  gives WAITING/0 and IDLE/min is tested at cp 0.9. One test-side expectation
  was corrected earlier at green: trigger IDLE clears the flag but keeps
  `trigger_since_ms` (written only on the rising edge per
  `iems_ev_trigger.h`), so A4 asserts 12000, not 0.
- On the trigger-entry tick, `next_state.trigger` copies the trigger state
  with only its embedded `active` flag cleared; `trigger_since_ms` survives
  and the phase is authoritative. Exit and BAD_CONFIG zero/preserve as
  specified.
- A NULL state is the zero state; an out-of-range phase is BAD_CONFIG with
  the input state preserved. Reasons are meaningful only when status is OK
  and are zero for stages that did not run.
- Diff is 1234 added source/test lines (header 142, implementation 114,
  tests 974, CMake 4), above the ticket's `<300` expectation; twelve vector
  groups, per-tick logging and the 10k property account for the test size,
  and no gate enforces the number.
- This file replaces the tracked EV-active `verify.md` inherited from
  `8d48e170`, as the task requires this slice's evidence at the worktree
  root; the EV-active evidence remains in git history.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN,
  v3 trace parity, coordinator/app wiring. No permanent submodule change;
  mutation i temporarily edited `iems_ev_active.c` and restored it.
- AGENTS.md 独立预期: the derivations above were written before the green
  implementation; the verifier should still independently derive at least
  one value (A2 200, A3 50/300.5, S23 1000/2000 or A5 222) from the ticket
  and v3.
