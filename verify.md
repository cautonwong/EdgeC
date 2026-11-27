# P5-03b-c5 verify: SOC-keep strategy adapter

Unit goal: wrap the migrated pure `iems_soc_keep_evaluate` as an
`iems_strategy_t` that fills the strategy group's SOC OVERRIDE slot. While
charging (ACTIVE, including PENDING_OFF) the adapter publishes a negative P;
every other state returns IDLE with no opinion. It does no cfg loading, IO,
wall-clock read or allocation; evaluator state lives only in the caller ctx.

Baseline: `integration-night-2026-11-27` `8f49f4fc`.
Worktree: `/tmp/iems-p5-03b-c5-soc/wt`; branch `worktree-P5-03b-c5-soc`.
Evidence logs: `/tmp/p5-03b-c5-soc-verify/`.

## Commits

- Red: `c96b48b4d3c90730349b19f5afe1c8017c38aed4` (header, factory stub,
  A0-A8/A11 vectors, 10k property, both CMake entries). 9 of 10 cases fail
  against the stub; log `red-run.log`.
- Green: `c3026e6b875ff2f0728cbf0497c6274a7c54457c` (adapter implementation;
  two test-harness corrections after the red run, see Deviations).

Only `cmd/iems/iems_soc_strategy.{h,c}` and `tests/test_iems_soc_strategy.c`
are new; the two CMakeLists register them. `iems_soc_keep`, the port and the
group are untouched.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 data shape: state + cfg cache + have_cfg + strategy type | `cmd/iems/iems_soc_strategy.h:56-61` |
| 1 module-static descriptor, kind SOC_KEEP, role OVERRIDE, 500 ms, self=ctx | `cmd/iems/iems_soc_strategy.c:109-117` |
| 2 NULL args / NULL cfg -> BAD_CONFIG; !auto_mode -> IDLE | `cmd/iems/iems_soc_strategy.c:38-54` |
| 2 cfg mapping and debounce 0 -> 3000 ms | `cmd/iems/iems_soc_strategy.c:22-36` |
| 2 cfg change or first tick resets to `iems_soc_keep_state_init()` | `cmd/iems/iems_soc_strategy.c:56-62` |
| 2 one evaluate call, state fed back | `cmd/iems/iems_soc_strategy.c:64-71` |
| 2 DISABLED/UNSUPPORTED/STALE/INACTIVE/PENDING_ON -> IDLE | `cmd/iems/iems_soc_strategy.c:78-84, 86-99` |
| 2 ACTIVE/PENDING_OFF -> OK, P bit only, signed P, static reason | `cmd/iems/iems_soc_strategy.c:86-104` |
| 3 PENDING_OFF keeps charging | `cmd/iems/iems_soc_strategy.c:90-92` |
| 4 pure: no allocation, clock, IO; state only in ctx | whole file; guards below |
| 5 `pcs_charge_max_kw <= 0` delegated to the soc_keep module | no adapter check; `iems_soc_keep.c:36-51` |

## Independent derivation from the spec (not from the new code)

Inputs for A2/A3/A4: `active=20`, `inactive=25`, `charge=10`, `max=20`,
`debounce=3000`, strategy type PERIOD_CTRL, auto_mode true. v3 switches when
`elapsed >= delay` (`strategy_sockeep.c:120-125`, `base/function.c:63-67`) and
keeps `get_sockeep_status()` true through the exit delay. Charge is
`-fabs(charge)` when `charge > 5`, else `-max_charge`
(`strategy_sockeep.c:65-72`).

A2 enter boundary:

1. `t=0, soc=50`: `50 >= active 20`, INACTIVE; no decision -> IDLE, P=0.
2. `t=1000, soc=19`: `19 < 20`, INACTIVE -> PENDING_ON, pending_since=1000.
   Not yet charging -> IDLE, P=0.
3. `t=3999`: `3999 - 1000 = 2999 < 3000` -> still PENDING_ON -> IDLE.
4. `t=4000`: `4000 - 1000 = 3000 >= 3000` -> ACTIVE. `10 > 5`, so
   `target = -fabs(10) = -10` -> OK, mask 0x01, P=-10.
   Log: `A2 ts= 4000 ... rc=OK state=ACTIVE ... mask=0x01 p=-10.000`.

A3 exit boundary:

1. ACTIVE at `t=4000`.
2. `t=5000, soc=26`: `26 >= inactive 25` -> PENDING_OFF, pending_since=5000.
   v3 still reports charging -> OK, P=-10, reason `soc:pending-off`.
3. `t=7999`: `2999 < 3000` -> PENDING_OFF, P=-10.
4. `t=8000`: `3000 >= 3000` -> INACTIVE, not charging -> IDLE, mask 0.

A4 cfg change:

1. `t=0, soc=19` -> PENDING_ON; `t=3000` -> ACTIVE, P=-10.
2. At `t=4000` charge changes 10 -> 12. The mapped cfg differs in
   `charge_power_kw`, so the state resets to `state_init()` before evaluating.
   `soc=19 < 20` -> PENDING_ON, pending_since=4000 -> IDLE, P=0.
3. `t=7000`: `3000 - 0 = 3000` since the reset -> ACTIVE. `12 > 5` ->
   P=-12. `t=7001` with the identical cfg keeps ACTIVE -> P=-12.

A5 mapping:

- `debounce=0` -> 3000: pending at 1000, 3999 short, 4000 ACTIVE.
- `debounce=500`: 1499 short, 1500 ACTIVE.
- `charge=5.0` -> not `> 5` -> `-max = -20`; `charge=6.0` -> `-6`.

## Commands and raw outputs

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_soc_strategy -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_soc_strategy' --output-on-failure
```

Configure rc=0 (`configure.log`), build rc=0 (`build-final.log`).

Red run (`red-run.log`, stub returns IDLE):

```text
[==========] tests: 10 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 9 test(s), listed below:
[  FAILED  ] test_a1_steady_idle
... test_a2/a3/a4/a5/a6/a7/a8/a11 ...
 9 FAILED TEST(S)
```

Binary exit code 9.

Green run (`green-run.log`):

```text
[==========] tests: 10 test(s) run.
[  PASSED  ] 10 test(s).
A8 property 10k: ok=278 idle=8641 bad_config=1081 counterexamples=0
A11 ts=1000 econ_calls=1 anti_calls=1 pf_calls=1 rc=OK mask=0x03 p=4.00 q=-3.50 reason=anti
A11 ts=4000 econ_calls=1 anti_calls=1 pf_calls=2 rc=OK mask=0x03 p=-10.00 q=-3.50 reason=soc:active-charge
```

Binary exit code 0. ctest (`ctest-green.log`):

```text
1/1 Test #138: test_iems_soc_strategy ...........   Passed    0.00 sec
100% tests passed, 0 tests failed out of 1
```

A11 detail: on the PENDING_ON tick the SOC slot has no opinion, so the group
falls back to economic (5.0) enveloped by anti_reverse (4.0). On the ACTIVE
tick the SOC -10 owns P, economic and anti_reverse are not called, PF still
merges its Q (-3.5), and the SOC reason is propagated verbatim.

## Deviations

- D1 (ticket formula vs soc_keep sign): ticket 业务规则 2 writes
  `pcs_p_kw = -d.target_power_kw`, and the invariant writes
  `pcs_p_kw == -target_power_kw <= 0`. The migrated evaluator already returns
  the negative-charge target (`iems_soc_keep.h:25-26`, `iems_soc_keep.c:58-63`
  returns `-fabs(charge)` / `-max`), so the literal negation yields +10 and
  violates both A2 (`P=-charge`) and the `<= 0` invariant. The adapter copies
  the evaluator target unchanged (`iems_soc_strategy.c:102-103`), matching v3
  (`strategy_sockeep.c:155-163` writes the negative `cfg.charge_power`).
  A2/A3/A8/A11 pin P <= 0.
- D2 (diff size): 813 inserted lines vs the ticket's "<400 expected". The
  production change is 190 lines (72 header + 118 source); the behavior matrix
  A0-A11 plus the 10k property needs 618 test lines, comparable to the existing
  `tests/test_iems_soc_keep.c` (615 lines).
- D3 (test harness corrections after the red commit, tests only): the property
  generator initially randomized `max_charge` every tick, which is part of the
  mapped cfg, so every tick correctly reset the state and OK was unreachable;
  `max_charge` now changes per config epoch and SOC is a random walk so a
  3 s pending window can complete. The dirty-buffer IDLE check now uses a fresh
  ctx because an ACTIVE ctx at soc=50 correctly enters PENDING_OFF (OK).
  Neither change weakens an expected value; both come from the spec.
- D4 (manual mode): the ticket does not say whether `!auto_mode` advances
  evaluator state. The adapter returns IDLE before `evaluate` and leaves state
  and cfg cache untouched, because no decision is under way.

## Mutations (A9, red then restored green)

Each mutation was applied to `cmd/iems/iems_soc_strategy.c`, rebuilt, run
(`mutation-*.log` contains the diff and the raw output), then reverted with
`git checkout --` and rebuilt; every restore exits 0 with 10/10 passing
(`restore-*.log`).

| id | mutation | failing cases | binary rc |
| --- | --- | --- | --- |
| a | `pcs_p_kw = -target` (P sign flipped) | A2, A3, A4, A5, A8, A11 | 6 |
| b | PENDING_OFF returns IDLE (no charge during exit delay) | A3 | 1 |
| c | `cfg_same` ignores `charge_power_kw` (no reset on cfg change) | A4 | 1 |
| d | debounce 0 passed as 0 instead of 3000 | A5 | 1 |

## Guards (A10)

All run from the worktree root with `--root .`, rc=0:

| guard | rc | last line |
| --- | --- | --- |
| `check_no_dynamic_memory.py` | 0 | `[ZERO_DYNAMIC_MEMORY_GUARD] No new violations.` |
| `check_stack_usage.py` | 0 | `[STACK_USAGE_GUARD] No new violations.` |
| `check_alloc_null.py` | 0 | `[ALLOC_NULL_GUARD] No violations.` |
| `check_component_boundary.py` | 0 | `[COMPONENT_BOUNDARY_GUARD] clean.` |
| `check_plane_isolation.py` | 0 | `[PLANE_ISOLATION_GUARD] No new violations.` |
| `check_open_closed_plugins.py` (OCP) | 0 | `[OCP_PLUGIN_GUARD] No new violations.` |

The adapter's status switch has 3 case labels, far below the OCP limit of 12.

## Case inventory

10 cmocka cases: A0 descriptor, A1 steady IDLE, A2 enter boundary
(2999/3000), A3 exit boundary (2999/3000, PENDING_OFF keeps P), A4 cfg-change
reset + cache hit, A5 debounce 0/500 and charge 5/6, A6 classification and
BAD_CONFIG (NULL args, NULL cfg, crossed thresholds, NaN, negative max),
A7 only-P-bit and dirty buffer, A8 10k property with dual-context
determinism, A11 group integration. Every tick prints
ts/soc/thresholds/state/reason/mask/P.

Residual: the descriptor is one module-static object per process (ticket rule
1), so two live SOC-keep instances would overwrite `self`; the property's
dual-context replay re-calls the factory per tick for that reason. With
`COVERAGE=ON`, repeated runs print a `libgcov ... overwriting an existing
profile data` warning; it does not affect rc.
