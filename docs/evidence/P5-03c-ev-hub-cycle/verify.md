# P5-03c EV hub step verify: one tick from site limit to per-pile write plan

Goal: `iems_ev_hub_step` takes the EV limit the group/coordinator already
decided plus the raw per-pile samples, and in one pure call assembles the
`iems_ev_run_pile_t` table with `iems_ev_hub_piles_build` and runs
`iems_ev_alloc_run` on it. It returns the assembled table next to
assigned/write/value/remaining/idle/no_weight. Phase stays owned by the group
EV slot: the entry has no phase state and never calls `iems_ev_phase_*`.
BAD_CONFIG is all-or-nothing over every output, `piles_out` included.

Baseline `integration-night-2026-11-27` tip `1f9540bd` (hub_piles, parity and
validation-scope merged). Worktree `/tmp/iems-p5-03c-ev-hub-cycle/wt`, branch
`worktree-P5-03c-ev-hub-cycle`. Not pushed, not merged.

The tracked root `verify.md` belongs to an earlier P5-03b slice; this slice
follows the `verify-p5-03c-ev-hub-piles.md` precedent and keeps its evidence in
its own file.

## Commits

- Red: `dead0014` (header contract, BAD_CONFIG stub, A1-A7 acceptance cases,
  both CMake entries; 8/8 tests red)
- Green: `3fc32d45` (composition; clang-format applied; 8/8 green)
- Evidence: this file

Production files: `cmd/iems/iems_ev_hub_step.h` (contract),
`cmd/iems/iems_ev_hub_step.c` (composition), `tests/test_iems_ev_hub_step.c`
(A1-A7), plus one line in `cmd/iems/CMakeLists.txt` and one block in
`tests/CMakeLists.txt`. No other module changed; hub_piles, run, plan and
setpoints are untouched.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 data shape, `piles_out` reuses `iems_ev_run_pile_t` | `cmd/iems/iems_ev_hub_step.h:68-85` |
| 2a required inputs, count cap, piles_out NULL only when count 0 | `cmd/iems/iems_ev_hub_step.c:38-45` |
| 2a outputs zeroed over min(count, 30) | `cmd/iems/iems_ev_hub_step.c:11-29` |
| 2b piles build failure -> reject | `cmd/iems/iems_ev_hub_step.c:50-54` |
| 2c run failure -> reject, piles_out also zeroed | `cmd/iems/iems_ev_hub_step.c:56-70` |
| 2d OK: write plan from run, table from build | `cmd/iems/iems_ev_hub_step.c:71` |
| 3 limit is input, no phase cfg/state, no phase call | `cmd/iems/iems_ev_hub_step.h:17-22` |
| 4 NO_STRATEGY, first_time folding, PCU_EN_CTRL | `cmd/iems/iems_ev_hub_step.h:23-34` |
| 4 negative limit passed through unchanged | `cmd/iems/iems_ev_hub_step.c:62`; `cmd/iems/iems_ev_hub_step.h:35-38` |
| 5 pure: no IO/clock/global/allocation | no such call in the module; one stack scratch pile at `:57` |
| empty table with NULL piles_out | `cmd/iems/iems_ev_hub_step.c:60`; `cmd/iems/iems_ev_hub_step.h:46-49` |

## Contract notes

- **Limit source.** `limit_kw` is the group/coordinator EV target (the group
  EV slot, or the coordinator's `target_ev_limit_kw`). The entry carries no
  phase config or state, and never calls `iems_ev_phase_*`. The caller must not
  also run the EV adapter's evaluate in the same tick; that would evaluate the
  phase twice. The limit is handed to run unchanged, and run owns the negative
  clamp and the control-off write surface.
- **NO_STRATEGY and first_time.** `control_enabled == false` is v3
  NO_STRATEGY: the allocation pipeline does not run, a valid online pile writes
  `rated_kw`, a valid offline pile writes `offline_power_kw`, and an invalid
  pile is not written. v3 writes that surface only on the first tick
  (`first_time`); this pure entry returns the write plan every tick, so the
  caller owns the first_time folding. The hub dedupes the repeated
  rated/offline writes.
- **PCU_EN_CTRL == 0.** With the charging-pile power-control master switch
  off, v3 never reaches `do_power_assign`, so the caller must not call this
  entry at all. That state is not expressed as `control_enabled == false`.
- **BAD_CONFIG.** NULL io/piles/assigned_kw/write/value_kw, count above 30, a
  NULL `piles_out` while count > 0, a piles rejection, or a run rejection
  returns BAD_CONFIG, zeroes every output over min(count, 30) entries
  (including the assembled `piles_out`) and never writes the input samples. A
  run rejection after a successful assembly still clears `piles_out`.
- **Empty table.** count 0 with non-NULL `piles` is OK and writes nothing. A
  NULL `piles_out` is accepted at count 0; run requires a non-NULL pile array,
  so the entry passes a scratch empty pile that count 0 never reads.

## Hand calculations (independent of the implementation)

A1, run A1 vector expressed as hub-piles samples, limit 100 FCFS control on.
P0/P1: type 6, rated present 5, set_power present 10, raw 0x8000 (high 0x80 =
128, 128 - 128 = 0; low 0; adjust 0 -> need 10), min present 2, real 5,
charge seconds 20 and 10. P2: read_ok false, offline_power present 3. P3:
enumerated false. Assembled table: [need 10/rated 5/min 2/real 5/ta 20,
need 10/rated 5/min 2/real 5/ta 10, offline 3, all zero]. Run: offline_total
3; FCFS order by max time 20 then 10; remain 97; each power = min(need 10,
rated 5) = 5, remain 87. Base: available 87; min fill does nothing (5 >= 2);
need fill tops both to 10; remaining = 100 - 3 - 20 = 77. Setpoints: online
values 10/10, offline 3, invalid not written. Expected assigned [10,10,0,0],
values [10,10,3,0], remaining 77.

A1b, hub-piles A1/A2 input. Type 1160 -> rated 160. Raw 0x7801: high 0x78 =
120, 120 - 128 = -8, low 1 -> adjust -8; SET_POWER 20 -> need 12. FCFS:
power = need 12 (12 < 160, > min 2), assigned 12; base leaves it because
assigned == need; remaining 100 - 12 = 88; value 12.

A2, parity AVG vector through the chain. Need 50/5, rated 50/10, min 5,
real 10, times 10/10 and 30/30, limit 6. Assembly gives the same table.
all_time = 20 + 60 = 80; avg_demand = 55/2 = 27.5; avg_rated = 60/2 = 30.
w0 = 1 + 2*(50/27.5) + 0.8*(50/30) + 1.5*(20/80) + 2.5*min(1, 50/50)
   = 1 + 3.636364 + 1.333333 + 0.375 + 2.5 = 8.844697.
w1 = 1 + 2*(5/27.5) + 0.8*(10/30) + 1.5*(60/80) + 2.5*min(1, 5/10)
   = 1 + 0.363636 + 0.266667 + 1.125 + 1.25 = 4.005303.
total 12.85; power_remain 6; shares 4.129820 and 1.870180. Base: available 0;
budget 0 + 4.129820 + 1.870180 = 6; min fill in weight order raises pile 0 to
5 (budget 5.129820) and pile 1 to 5 (budget 2.0); the total 10 > 6 clamps from
the low-weight end and zeroes pile 1. Final assigned [5,0], remaining
6 - 0 - 5 = 1; values [5,0].

A3, negative need and negative limit. Raw 0x7801 with SET_POWER absent gives
need -8; type 6 rated 60, min 1, real 10, times 10/10. Control on limit 5:
plan clamps need to 0, FCFS skips it, base min fill assigns 1, remaining 4,
value 1. Control on limit -20: run clamps the plan limit to 0, assigned 0,
remaining 0, value 0, and the valid pile is still written (write true).
Control off limit -20: NO_STRATEGY writes rated 60 as assigned/value, and
remaining = max(-20 - 60, 0) = 0.

## Commands and raw results

All commands from `/tmp/iems-p5-03c-ev-hub-cycle/wt`; logs in
`/tmp/p5-03c-ev-hub-cycle-verify/`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0 (configure.log)
cmake --build build --target test_iems_ev_hub_step -j"$(nproc)"
# red stub rc=0 (build-red.log); green rc=0 (build-green.log, build-green-format.log)
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_ev_hub_step' --output-on-failure
```

Red run against the stub (`red.log`), rc=8:

```
[==========] tests: 8 test(s) run.
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 8 test(s), listed below:
...
 8 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
```

Green run after the implementation (`green.log`), rc=0:

```
1/1 Test #170: test_iems_ev_hub_step ...........   Passed    0.01 sec
100% tests passed, 0 tests failed out of 1
```

Direct binary run (`green-final.log`), rc=0, shows per-case limit/strategy/
control plus per-pile results and the property summary:

```
[==========] tests: Running 8 test(s).
A1 status=0 ... A1b status=0 ... A2 status=0 ... A3 status=0 ...
A7 property cases=10000 failing_cases=0 violations=0
[==========] tests: 8 test(s) run.
[  PASSED  ] 8 test(s).
```

clang-format 14.0.0: `clang-format --dry-run --Werror` on the three new files,
rc=0 after `clang-format -i`.

Six guards, all rc=0 (`guard-*.log`):

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

## Mutations (ticket A8)

Every mutation was applied to `cmd/iems/iems_ev_hub_step.c`, rebuilt, run, and
reverted with `git checkout --`; each revert rebuilt and reran green
(`mutation-<id>-restored.log`, rc=0). Logs are
`/tmp/p5-03c-ev-hub-cycle-verify/mutation-<id>.log`.

| id | mutation | expected red case | observed |
| --- | --- | --- | --- |
| a | `run.limit_kw = 0.0` instead of `io->limit_kw` | A1/A2 limit enters the chain | A1, A1b, A2, A3, A5, A6, A7 failed; ctest rc=8; `MISMATCH A1 assigned0 actual=0 expected=10` |
| b | return OK after a successful piles build, skipping run | A1 assigned/value | all 8 failed; ctest rc=8; `MISMATCH A1 assigned0 actual=-1 expected=10` |
| c | `reject` returns BAD_CONFIG without zeroing outputs | A4 atomicity | A4 and A7 failed; ctest rc=8 |
| d | `run.control_enabled = true` forced | A5 control-off surface | A3, A5, A7 failed; ctest rc=8; `MISMATCH A5 ctrl-off online assigned actual=10 expected=60` |

Final state after the reverts: `green-final.log`, rc=0, 8/8 tests pass;
working tree clean at `3fc32d45` before the evidence commit.

## Residuals

- Only the focused suite ran. Full ctest, the remaining CI gates, ASAN/UBSAN/
  TSAN and the mutation-guard manifest were not run, per the ticket.
- No device writes, tag reads, config loading or coordinator wiring: those stay
  with the caller; this slice provides the pure hub tick only.
- The 30/31 pile adjudication and any v3 trajectory comparison are out of
  scope (ticket non-goals).
- Count 0 with a NULL `piles_out` needs the one-line scratch pile because
  `iems_ev_alloc_run` requires a non-NULL pile array even for an empty table.
