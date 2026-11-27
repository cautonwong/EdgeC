# P5-03c EV hub piles verify: pure per-pile assembly

Goal: `iems_ev_hub_piles_build` turns per-pile raw samples and present flags
into the `iems_ev_run_pile_t[]` that `iems_ev_alloc_run` consumes, migrating the
per-pile assembly of v3 `src/ems/evhub_management.c:598-699`. The module owns
the rated table, PowerAdjust decode, 1.0 min floor, charge-time conversion,
offline field policy and present-flag semantics. It does no tag reads, IO,
clock, allocation or globals; the caller keeps the first-read cache.

Baseline `integration-night-2026-11-27` tip `25ca05a0`.
Worktree `/tmp/iems-p5-03c-ev-hub/wt`, branch `worktree-P5-03c-ev-hub`.
Not pushed, not merged.

## Commits

- Red: `91be1b99` (header contract, BAD_CONFIG stub, 9 acceptance cases, both
  CMake entries; 9/9 red)
- Green: `1652c058` (assembly; clang-format applied; 9/9 green)
- Evidence: this file

Production files: `cmd/iems/iems_ev_hub_piles.h` (contract),
`cmd/iems/iems_ev_hub_piles.c` (assembly), `tests/test_iems_ev_hub_piles.c`
(A1-A8), plus one line in `cmd/iems/CMakeLists.txt` and one block in
`tests/CMakeLists.txt`. No other module changed. The tracked root `verify.md`
belongs to the P5-03b c6 slice and was not touched; this slice follows the
`verify-p5-03b-c7-ev.md` precedent and keeps its evidence in its own file.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 data shape, `out` reuses `iems_ev_run_pile_t` | `cmd/iems/iems_ev_hub_piles.h:77-106` |
| 2 enumerated -> valid, zero when not enumerated | `cmd/iems/iems_ev_hub_piles.c:58-60` |
| 2 online_eff, offline flag | `cmd/iems/iems_ev_hub_piles.c:62-64` |
| 2 rated table | `cmd/iems/iems_ev_hub_piles.c:13-28` |
| 2 min floor 1.0 | `cmd/iems/iems_ev_hub_piles.c:69-71` |
| 2 offline_power from present flag, floor 0 | `cmd/iems/iems_ev_hub_piles.c:36-39,65` |
| 2 PowerAdjust decode, need = set + adjust | `cmd/iems/iems_ev_hub_piles.c:30-34,72-73` |
| 2 real power passthrough (online only) | `cmd/iems/iems_ev_hub_piles.c:74` |
| 2 durations, B uses SEC_B | `cmd/iems/iems_ev_hub_piles.c:75-76` |
| 2 offline keeps only offline_power | `cmd/iems/iems_ev_hub_piles.c:66` |
| 3 validation and zeroing, min(count, 30) | `cmd/iems/iems_ev_hub_piles.c:41-56,79-97` |
| 3 count 0 with NULL piles/out is OK | `cmd/iems/iems_ev_hub_piles.c:82-84` |
| 4 pure, no stack array | no IO/alloc/global/array in the module |

## Deviations recorded in the header

| deviation | v3 | EdgeC | header |
| --- | --- | --- | --- |
| B charge time uses the B seconds | v3:685-686 adds `CHARGE_TIME_SECOND_A` to both times | `charge_min_b * 60 + charge_sec_b` | `iems_ev_hub_piles.h:29-32` |
| offline fields zeroed | first online read keeps rated/min/need/real/times while offline | only offline_power survives; run never reads the others for offline piles | `:32-36` |
| offline_power honored before the first online read | read only inside the first successful online branch, so a never-online pile stays 0 | present value used for any enumerated pile | `:43-46` |
| 30-pile cap source | `MAX_CHARGER_NUM` loop | `IEMS_EV_RUN_MAX_PILES` = 30, matching `docs/design/strategy-classification.tsv` `ev_allocation` (120 points/cycle at 2 reads + 2 writes per pile) | `:56-59` |
| present flag means read, absent is not 0 | tag reads return a value with no presence bit | absent rated/min/set/offline values are never inspected | `:37-42` |

## Hand calculations (independent of the implementation)

A1 rated table. Type > 1000 enters the table: 1160 -> 160; 1240 and 2240 ->
240; 1001 and 3000 fall to the default -> 160. Type 999 is in 1..1000 and is
not 6 -> 60; type 2 -> 60. Type 6 uses the tag only when present: 55 -> 55,
absent -> 0 even with the raw value 55. Type 0 and -1 -> 0.

A2 PowerAdjust. 0x7801: high byte 0x78 = 120, 120 - 128 = -8; low byte 1;
adjust = -8 * 1 = -8. SET_POWER absent contributes 0, so need = 0 + (-8) = -8.
0x8002: high 0x80 = 128, 128 - 128 = 0; adjust = 0 * 2 = 0, need 0. 0x7F03:
high 0x7F = 127, 127 - 128 = -1; low 3; adjust = -3, need -3. 0x7801 with
SET_POWER 20: need = 20 + (-8) = 12.

A4 durations. A = 3 * 60 + 4 = 184. B = 5 * 60 + 6 = 306. v3 would give B =
5 * 60 + 4 = 304 because it reads the A seconds; the module must give 306. A
negative second (-1 with min_a 0) is BAD_CONFIG.

A5 offline. List inputs: type 6, rated 55 (present), min 5 (present),
offline_power 3 (present), raw 0x7801, set 10 (present), real 7, times 3:4 and
5:6. With read_ok=false or online=false the output must be valid=true,
offline=true, offline_power=3, and need=rated=min=real=ta=tb=0; the raw values
are all nonzero, so a missing zeroing branch fails. With offline_power absent
(value 9 left in the struct) the output offline_power is 0. An online pile with
offline_power present 3 keeps 3.

## Commands and raw results

All commands from `/tmp/iems-p5-03c-ev-hub/wt`; logs in
`/tmp/p5-03c-ev-hub-verify/`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0 (configure.log)
cmake --build build --target test_iems_ev_hub_piles -j"$(nproc)"
# red stub: rc=0, no first-party warnings (build-red.log)
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_ev_hub_piles' --output-on-failure
```

Red run (`red.log`), rc=8:

```
[==========] tests: 9 test(s) run.
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 9 test(s), listed below:
...
 9 FAILED TEST(S)
0% tests passed, 1 tests failed out of 1
```

Green run after the implementation (`green-final.log`), rc=0:

```
1/1 Test #169: test_iems_ev_hub_piles ...........   Passed    0.06 sec
100% tests passed, 0 tests failed out of 1
```

Direct binary run (`green-verbose.log`) shows the per-pile input/output log and
the property summary:

```
[==========] tests: Running 9 test(s).
A8 property cases=10000 failing_cases=0 failures=0
[==========] tests: 9 test(s) run.
[  PASSED  ] 9 test(s).
```

Sample rows from that log: A1 has 11 vectors (the 11 `A1[0]` rows above);
A4 row `times=3:4/5:6 -> ... ta=184 tb=306`; A5 rows print
`enum=1 read_ok=0/1 online=1/0 -> out valid=1 offline=1 ... offline=3 ta=0 tb=0`.

Six guards, all rc=0 (`guard-*.log`):

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

## Mutations (A9)

Every mutation was applied to `cmd/iems/iems_ev_hub_piles.c`, rebuilt, run, and
reverted with `git checkout --`; the final run is green again. Each log is
`/tmp/p5-03c-ev-hub-verify/mutation-<id>.log`.

| id | mutation | expected red case | observed |
| --- | --- | --- | --- |
| a | 1160 case returns 240.0 | A1 (1160 -> 160) | `MISMATCH A1 rated actual=240 expected=160`; A1 and A8 failed; ctest rc=8 |
| b | `if (min_kw < 1.0) min_kw = 1.0;` removed | A3 (0.5 -> 1.0) | A3 and A8 failed; ctest rc=8 |
| c | B time adds `charge_sec_a` (v3 bug) | A4 (B 306) | A4 and A8 failed; ctest rc=8 |
| d | offline early return removed, so offline keeps rated/min/need/real/times | A5 (offline fields 0) | `MISMATCH A5 offline need actual=2 expected=0`; A5 and A8 failed; ctest rc=8 |

Note on (a): deleting the explicit `case 1160` alone is behavior-identical,
because the v3 default for types above 1000 is also 160, and A1 correctly stays
green. The mutation therefore changes the 1160 value to 240 so the table entry
is actually observable; A1 and the A8 reference model catch it.

## Residuals

- Only the focused suite ran. Full ctest, ASAN/UBSAN/TSAN and the remaining CI
  gates were not run, per the ticket.
- Tag reading, first-read caching and device writes stay with the caller; no
  real-device or v3 trajectory comparison was done (non-goal).
- `iems_ev_alloc_run` and the plan/setpoint modules were not changed; wiring
  this producer into the hub loop is a later slice.
