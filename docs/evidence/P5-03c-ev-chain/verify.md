# P5-03c EV-chain verify: coordinator port -> group EV slot -> hub plan

Goal: pin the production EV seam with one end-to-end test and no production
change. `iems_coordinator_evaluate_cycle_periods_port` builds the snapshot and
calls the caller's group once; the group's EV slot runs the real
`iems_ev_strategy` adapter, which is the only phase owner in the tick; the
coordinator publishes that adapter's `EV_LIMIT` as `target_ev_limit_kw` /
`has_ev_limit`; the test passes the same limit plus raw pile samples to
`iems_ev_hub_step`, which assembles and plans every pile. Ticket
`/home/edge/migration/p5-03c-ev-chain-test-2026-11-28.md`.

Worktree `/tmp/iems-p5-03c-ev-chain/wt`, branch
`worktree-P5-03c-ev-chain`, base `58ce5fc6` (integration-night tip). The
delivery commit adds two files and one registration: `tests/test_iems_ev_chain.c`
(new, 4 cases), the `tests/CMakeLists.txt` target, and this evidence file.
Production code: 0 lines changed.

## Commands and raw output

Configure (ticket command, log `configure.log`):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0, GNU 11.4.0, build files written to /tmp/iems-p5-03c-ev-chain/wt/build
```

Build (log `build-green.log`, `build-formatted.log`):

```sh
cmake --build build --target test_iems_ev_chain -j"$(nproc)"
# rc=0, no warnings
```

Focused ctest (log `ctest-final.log`):

```sh
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_ev_chain' --output-on-failure
# rc=0
```

```
Test project /tmp/iems-p5-03c-ev-chain/wt/build
    Start 171: test_iems_ev_chain
1/1 Test #171: test_iems_ev_chain ...............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

Direct run (log `direct-green.log`; the trailing gcov "overwriting profile"
line is COVERAGE-build noise):

```
[==========] tests: Running 4 test(s).
[ RUN      ] test_a1_active_chain
A1 t=1000 phase=0 target=0.000000 has_ev=1 trigger=1 since=1000
A1 t=3000 phase=1 target=200.000000 has_ev=1 prev_target=200.000000
A4 replay rc=0 ev=200.000000 phase=1
A1 hub status=0 limit=200 control=1
  pile[0] assigned=10 write=1 value=10
  pile[1] assigned=10 write=1 value=10
  pile[2] assigned=0 write=1 value=3
  pile[3] assigned=0 write=0 value=0
  remaining=177 idle=0 no_weight=0
[       OK ] test_a1_active_chain
[ RUN      ] test_a2_idle_chain
A2 t=1000 cp=0 phase=0 target=16.000000 has_ev=1 trigger_reason=idle
A2 hub status=0 limit=16 control=1
  pile[0] assigned=1 write=1 value=1
  remaining=15 idle=0 no_weight=0
[       OK ] test_a2_idle_chain
[ RUN      ] test_a3_control_off_chain
A3 hub limit 200 status=0 limit=200 control=0
  pile[0] assigned=5 write=1 value=5
  pile[1] assigned=5 write=1 value=5
  pile[2] assigned=0 write=1 value=3
  pile[3] assigned=0 write=0 value=0
  remaining=187 idle=0 no_weight=0
A3 hub limit 16 status=0 limit=16 control=0
  remaining=3 idle=0 no_weight=0
[       OK ] test_a3_control_off_chain
[ RUN      ] test_a5_channels_independent
A5 t=3000 P=-10.000000 Q=1.500000 EV=200.000000 has_ev=1 phase=1
A5 hub status=0 limit=200 control=1
  remaining=177 idle=0 no_weight=0
[       OK ] test_a5_channels_independent
[==========] tests: 4 test(s) run.
[  PASSED  ] 4 test(s).
```

## Hand calculations

Sources: the ticket five-column spec, `iems_ev_trigger.h` (cp >= 1 kW latch,
2000 ms, target `max(min(floor((threshold - grid) * ratio), max_limit), 0)`),
`iems_ev_alloc_fcfs.h`, `iems_ev_alloc_base.h`, `iems_ev_hub_step.h`, and the
documented goldens of `test_iems_ev_strategy.c`,
`test_iems_coordinator_strategies.c` and `test_iems_ev_hub_step.c`.

A1 ACTIVE chain. cfg `u.ev.enable=true, max_load_kw=1000,
overload_start_kw=800`; trigger ratio 1, min 16, max 500; cp 1.5, grid 800.

- t=1000: cp >= 1 starts the latch (`trigger=true`, `since=1000`), elapsed 0 <
  2000 -> WAITING, target 0. The adapter returns OK with `EV_LIMIT=0`, so
  `has_ev_limit=true`, `target_ev_limit_kw=0`.
- t=3000: elapsed 2000 >= 2000 -> TRIGGERED, target
  `floor((1000 - 800) * 1) = 200`; phase INACTIVE -> ACTIVE,
  `active.prev_target_kw = 200`. Group merge -> `has_ev_limit=true`,
  `target_ev_limit_kw=200`.
- Hub, hub-step A1 piles (2 online: need 10, rated 5, min 2, real 5, times
  20 s and 10 s; 1 offline with offline_power 3; 1 non-enumerated), FCFS,
  limit 200, control on. FCFS: `remain = 200 - 3 = 197`, power
  `min(need 10, rated 5) = 5` (>= min 2) each -> [5, 5]. Base: available
  `200 - 3 - 10 = 187`; min fill no-op (5 >= 2); need fill raises both to 10.
  total `3 + 20 = 23 <= 200`; idle fill no-op (real 5). Remaining
  `200 - 3 - 20 = 177`. Values [10, 10, 3, 0], writes [1,1,1,0].

A2 IDLE chain. cp 0 -> trigger IDLE, target `min_limit_kw = 16`; phase stays
INACTIVE; `has_ev_limit=true`, `target_ev_limit_kw=16`. Hub, hub-step A3 pile
(type 6, rated 60, min 1, SET_POWER absent, raw `0x7801` -> adjust
`(120 - 128) * 1 = -8`), FCFS, limit 16, control on. Need -8 clamps to 0, so
FCFS does not participate; base min fill: available `16`, budget 16 >= min 1,
assigned 1. Remaining `16 - 0 - 1 = 15`; value 1.

A3 control off. Same ACTIVE tick (limit 200). Hub `control_enabled=false` is
v3 NO_STRATEGY: online value = rated 5, offline value = 3, invalid unwritten.
Assigned online 5 each, remaining `200 - 3 - 10 = 187`. With limit 16 the
write/value bytes are identical and remaining is `16 - 3 - 10 = 3`, so the
limit does not reach the write surface.

A5 channel independence. One t=3000 tick:
- SOC 19 < active 20, pending edge at t=1000, delay 2000 -> ACTIVE at t=3000,
  `P = -charge 10`.
- PF fresh RUNNING prewarm, p 800, q 300, pf 0.9, q_avail 50, target 0.97:
  `qt = 800*tan(acos(0.97)) = 200.27`, `q_edge = 199.97`,
  `q_target = clip(300, +-199.97) = 199.97`; feed-forward
  `300 - 199.97 = 100.03`, feedback `1.0 * 100.03 * 0.30 = 30.01`, raw
  command `130.04 / gain_use 2.0 = 65.02` clips to q_avail 50, then the 0.03
  ramp caps the first step at `50 * 0.03 = +1.5`.
- EV trigger fires as in A1 -> EV limit 200.
The group emits all three channels: P -10, Q 1.5, EV 200; the EV limit still
drives the hub to the A1 plan (remaining 177).

A4 single phase owner. The test snapshots the phase state after t=1000, runs
the t=3000 port tick, then replays one adapter `step` on a second ctx seeded
with that pre-tick phase and the coordinator's exact EV-visible snapshot
(clock 3000, grid p 800, s 800, cp 1.5, cfg, auto_mode). The replay's
`ctx.phase` equals every documented field of the group adapter's post-tick
`ctx.phase`. Two evaluates in one tick would have advanced the ACTIVE
sub-state past this single-step result. Before and after the hub call,
`memcmp(&f.ev.phase, &post_tick, sizeof)` is 0, so the hub cannot touch phase.

## A6: mutations

Each mutant was applied to the clean tree, built, run, then restored with
`git checkout -- <file>`; after the last restore the production diff is empty
and focused ctest is green again (`ctest-restored.log`, rc=0).

| mutant | change | mutant build | mutant test | intended red |
| --- | --- | --- | --- | --- |
| a | `iems_coordinator_apply_group` maps no EV bit (`if (0)`) | rc=0 | rc=4, 4/4 failed | A1/A2/A5 `has_ev_limit is not true`; target 0 |
| b | `iems_ev_strategy` publishes `ev_limit_kw = 0` | rc=0 | rc=4, 4/4 failed | A1 t=3000 target 0 with `has_ev=1`, prev_target 200 |
| c | `iems_ev_hub_step` substitutes 500 (ctx `cp_max_kw`) for `io->limit_kw` | rc=0 | rc=4, 4/4 failed | A1 hub remaining 477 vs 177; A2 499 vs 15; A3 487/487 |

Diffs `mutation-*.diff`; full logs `mutation-*.log` in
`/tmp/p5-03c-ev-chain-verify/`.

## A7: guards

Run from the worktree root with `python3 ci/scripts/<name>.py --root .`; logs
`/tmp/p5-03c-ev-chain-verify/guard-*.log`.

| guard | rc |
| --- | --- |
| check_no_dynamic_memory | 0 |
| check_stack_usage | 0 |
| check_alloc_null | 0 |
| check_component_boundary | 0 |
| check_plane_isolation | 0 |
| check_open_closed_plugins (OCP) | 0 |

## Notes and residual

- The replay compares the phase state field by field, not byte for byte:
  padding inside `iems_ev_phase_state_t` comes from stack locals and differs
  between two evaluations of the same inputs (observed during development).
  The hub before/after check stays byte for byte because it inspects the same
  untouched object. All documented state fields compared equal.
- `control_enabled` is an `iems_ev_hub_step` input, not a coordinator or group
  field, so A3 drives the ACTIVE tick's limit through two hub calls instead of
  a control-off port tick. This matches the hub contract (v3 NO_STRATEGY).
- The new test file is 516 lines including a 47-line hand-calculation header
  and shared cfg/adapter/hub fixtures; the ticket's "<350 lines" was an
  expectation, production change is 0. Sibling slice tests run 600-1400 lines.
- `clang-format` on the new file is clean (no pre-existing violations).
- Not run per ticket: full ctest, gates, ASAN/TSAN. No push, no merge.
- The test uses the real module-static adapter handles, so each test keeps its
  own fixture and re-points `group.ev` after the A4 replay (the constructor is
  a per-process singleton, documented in `iems_ev_strategy.h`).
