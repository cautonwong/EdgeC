# P5-03b c7c verify: EV apparent power comes from the port grid sample

Goal: the EV phase's apparent power has one source, the port grid sample.
`iems_coordinator_cycle_port_t` gains `grid_s_kva` and writes it to
`in.grid.s_kva`; the EV adapter reads `in->grid.s_kva`; `iems_ev_strategy_ctx_t`
drops `grid_apparent_kw`. Ticket
`/home/edge/migration/p5-03b-c7c-ev-apparent-2026-11-28.md`.

Worktree `/tmp/iems-p5-03b-c7c-ev-apparent/wt`, branch
`worktree-P5-03b-c7c-ev-apparent`, base `1f9540bd` (integration-night tip).

- red commit: `87132071` (port field declaration + forwarding cases)
- green commit: `e1b9f4c6` (forwarding, adapter read, ctx field removal,
  fixture migration)
- evidence commit: the commit that adds this file
- production + test diff vs base: 6 files, +83 / -20; this evidence file adds
  one file

## Commands and raw output

Configure (ticket command, log `/tmp/p5-03b-c7c-verify/configure-baseline.log`):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0
```

Baseline build and focused run before any edit (logs
`/tmp/p5-03b-c7c-verify/build-baseline.log`, `ctest-baseline.log`):

```sh
cmake --build build --target test_iems_ev_strategy test_iems_coordinator_strategies -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_ev_strategy|test_iems_coordinator_strategies' --output-on-failure
# build rc=0, ctest rc=0
# 2/2 passed; binaries: 13 and 36 tests
```

Green build and focused run after the change (logs
`/tmp/p5-03b-c7c-verify/build-restored.log`, `ctest-final.log`,
`treatment-ev-strategy.log`, `treatment-coordinator.log`):

```sh
cmake --build build --target test_iems_ev_strategy test_iems_coordinator_strategies -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_ev_strategy|test_iems_coordinator_strategies' --output-on-failure
# build rc=0, ctest rc=0
```

```
1/2 Test #145: test_iems_coordinator_strategies ...   Passed    0.00 sec
2/2 Test #172: test_iems_ev_strategy ..............   Passed    0.00 sec
100% tests passed, 0 tests failed out of 2
```

```
[==========] tests: 13 test(s) run.
[  PASSED  ] 13 test(s).
property: 10000 ticks, ok=1807 idle=8109 bad_config=84 enabled=1891 disabled=8109 overrides=12020 entries=72 exits=72, 0 violations
```

```
c7c A2 probe -> in.grid.s=1100.000000
c7c A2 EV overload -> EV=449.000000 reason=ev:overload
[       OK ] test_c7c_a2_port_s_forwarded
[==========] tests: 37 test(s) run.
[  PASSED  ] 37 test(s).
```

## Red first

A2 (port s forwarding to the overload path), red commit `87132071`. The port
field existed but the entry did not write it, so the probe read 0
(`/tmp/p5-03b-c7c-verify/red-a2.log`):

```
c7c A2 probe -> in.grid.s=0.000000
[  FAILED  ] test_c7c_a2_port_s_forwarded
1 FAILED TEST(S)
```

A3 (ctx has no `grid_apparent_kw`, compile-time). Script
`/tmp/p5-03b-c7c-verify/check-a3.sh` compiles a misuse snippet against the
public header and requires it to fail. Baseline
(`/tmp/p5-03b-c7c-verify/a3-red.log`, rc=1):

```
A3 FAIL: ctx->grid_apparent_kw still compiles (dual source alive)
cmd/iems/iems_ev_strategy.h:69:    double grid_apparent_kw;       /* overload sample */
```

Final (`/tmp/p5-03b-c7c-verify/a3-green.log`, rc=0):

```
A3 PASS: ctx->grid_apparent_kw no longer compiles
<stdin>:2:47: error: 'iems_ev_strategy_ctx_t' has no member named 'grid_apparent_kw'
```

This is the type-level proof that the ctx cannot carry a second meter value.
The phase input field `iems_ev_phase_input_t.grid_apparent_kw` is unchanged
(non-goal: phase module untouched); it is fed from `in->grid.s_kva` only.

## A1: the migrated vectors keep their old outputs

Mapping old ctx value to new source; the EV binary logs are byte-identical
except for the one added A7 case (`/tmp/p5-03b-c7c-verify/ev-log.diff`):

| vector | old ctx `grid_apparent_kw` | new `in.grid.s_kva` | expected output (unchanged) |
| --- | --- | --- | --- |
| fixture default | 800 | 800 | used by A2/A6/A11 |
| A3 overload start 50 / 180 | 1100 | 1100 | 449 / 499 at t=13000 |
| A4 overload | 1100 | 1100 | 50 at t=13000 |
| A4 bess stable gap | 800 | 800 | 699 at t=38000 |
| A5 override / retain | 1100 | 1100 | 50 / 16 |
| A5b zero/negative/NaN start | 1100 | 1100 | 499 |
| A6 overload | 1100 | 1100 | 50 |
| A8 10k property | rng 0..1400 | same rng 0..1400 | 0 violations, same counters (72/72 entries/exits) |
| c8 A2 five slots | 800 | `port.grid_s_kva` 800 | EV 400 at t=3000 and t=4000 |

Independent expected-value derivation (from the ticket/v3 rules, not the
implementation): overload target = `cp_current - max(floor(max_grid -
expansion_start), 0)`, floored at `min_limit 16`. With cp 499, max_grid 100,
expansion 50 that is `499 - 50 = 449`; with expansion 600 it is `499 - 0 =
499`; A4 is `max(100 - floor(850 - 800), 16) = 50`; A5 retain is
`max(100 - floor(850 - 700), 16) = 16`.

A4: all 13 pre-existing EV cases run with migrated fixtures and unchanged
literal expectations. The only EV-log difference is the new A7 non-finite-s
line:

```
68a69
> A7-nan-apparent ... apparent=nan ... rc=3 phase=1->1 mask=0x0 ... reason=(null) ts=1000
```

Coordinator log difference is only the new case and the count
(`/tmp/p5-03b-c7c-verify/coord-log.diff`); the 36 pre-existing outputs are
byte-identical, including c8 A2:

```
1c1
< [==========] tests: Running 36 test(s).
---
> [==========] tests: Running 37 test(s).
115,116c115,120
< [==========] tests: 36 test(s) run.
< [  PASSED  ] 36 test(s).
---
> [ RUN      ] test_c7c_a2_port_s_forwarded
> c7c A2 probe -> in.grid.s=1100.000000
> c7c A2 EV overload -> EV=449.000000 reason=ev:overload
> [       OK ] test_c7c_a2_port_s_forwarded
> [==========] tests: 37 test(s) run.
> [  PASSED  ] 37 test(s).
```

## A5: mutations

Each mutant was built and both focused binaries run, then the source was
restored and rebuilt green. Logs `/tmp/p5-03b-c7c-verify/mutation-*.log`.

| mutant | change | EV binary | coordinator binary |
| --- | --- | --- | --- |
| a | adapter feeds `0.0` instead of `in->grid.s_kva` | rc=6, failed a3/a4/a5/a5b/a6/a7 | rc=1, failed `test_c7c_a2_port_s_forwarded` |
| b | port entry writes `0.0`, drops forwarding | rc=0 | rc=1, failed `test_c7c_a2_port_s_forwarded` (probe s=0) |
| c | adapter feeds `in->grid.q_kvar` instead of s | rc=6, same six EV cases | rc=1, failed `test_c7c_a2_port_s_forwarded` (EV=499 reason=ev:active) |

Restored state rerun: ctest rc=0, 13 + 37 passed.

## A6: guards

Run from the worktree root with `python3 ci/scripts/<name>.py --root .`; logs
`/tmp/p5-03b-c7c-verify/guard-*.log`.

| guard | rc |
| --- | --- |
| check_no_dynamic_memory | 0 |
| check_stack_usage | 0 |
| check_alloc_null | 0 |
| check_component_boundary | 0 |
| check_plane_isolation | 0 |
| check_open_closed_plugins (OCP) | 0 |

## Notes and residual

- `port == NULL` keeps `in.grid.s_kva` at 0. The default two-slot group does
  not read the field, so the public old entry cannot observe the fallback;
  the invariant is enforced by the one assignment
  `in.grid.s_kva = port ? port->grid_s_kva : 0.0;` and documented in the
  header. No separate test asserts it.
- The forwarding test uses a probe slot to capture the coordinator-built
  snapshot, then runs the real EV adapter on that exact snapshot. This asserts
  both the forwarded value (1100) and `reason=ev:overload` with target 449,
  which only the overload arm produces.
- clang-format on the two coordinator files reports pre-existing violations
  (present at base); unrelated lines were not reformatted.
- The A8 property test covers non-finite s only via the new A7 case, not in
  the random loop (same as the old ctx sample coverage).
