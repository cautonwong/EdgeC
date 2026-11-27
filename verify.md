# P5-03c slice PF-fault verify: pure FAULT safety-ramp/recovery step (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-pf-fault/wt`, branch `worktree-P5-03c-pf-fault`,
base `integration-night-2026-11-27` `cd114148`. Not pushed, not merged.

- Red commit `fff7e0d653976bb436b2a5f120de2d13c813cd13` (`fff7e0d6`):
  contract header, zero-decision stub, A1-A8 tests, both CMake registrations.
- Green commit `65dbec749dc3982644d85afe00d713ed7b1f3c8c` (`65dbec74`):
  ramp/recovery implementation. This verify file is the commit after it.

## Goal

Migrate only the v3 PF `PF_STATE_FAULT` tick to a pure
`iems_pf_fault_step(in)`: halve the model command while `|q| > 0.50`, zero it
at or below the threshold, then report DISABLED, RECOVERED (caller moves to
STANDBY and clears the filter) or STAY. No IO, clock, state storage, state
transition execution or wiring.

## Source mapping and rule order

`/home/edge/iems_v3/src/ems/strategy/strategy_pf_ctrl.c`:

- `:897-930` `PF_STATE_FAULT`: `|q_cmd_model| > 0.5` calls
  `pf_safe_ramp_down` and breaks, before the enabled/recovery checks.
- `:904-911` zero branch: zero `q_cmd_model`/`q_last_cmd`/percent, then
  `EnPFCtrl != 1` -> DISABLED.
- `:912-928` meter online and at least one PCS online -> STANDBY with
  `filter_initialized = 0`; otherwise FAULT stays.
- `:448-462` `pf_safe_ramp_down`: `q_new = q * 0.5`; `|q_new| < 0.5` -> 0.
  The helper's leading `|q| < 0.5` return at `:450-454` is unreachable from
  the FAULT call site because the caller tests `|q| > 0.5` first; the ticket's
  zero branch models that caller-side split.

The implementation reuses `iems_pf_apply_factor(q, IEMS_PF_RAMP_DOWN)` from
`cmd/iems/iems_pf_safety.h` for the halving and the 0.50 floor; no second copy
of the threshold. No ticket rule conflicts with v3.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-pf-fault/wt`. Build parallelism is `-j2`
because four cores are shared by parallel night agents.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_pf_fault -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_fault
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_pf_fault' --output-on-failure

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

Configure rc=0 (`/tmp/p5-03c-pf-fault-verify/configure.log`). Both build and
focused ctest ran on red and green; rcs are in the sections below.

### Red first (`fff7e0d6`, stub returns a zero decision)

Build rc=0; the stub compiles and links, then all eight tests fail:

```
[  PASSED  ] 0 test(s).
[  FAILED  ] test_a1_ramp_halves
[  FAILED  ] test_a2_ramp_to_zero
[  FAILED  ] test_a3_boundary
[  FAILED  ] test_a4_ramp_before_enable
[  FAILED  ] test_a5_recovery
[  FAILED  ] test_a6_disabled
[  FAILED  ] test_a7_bad_config
[  FAILED  ] test_a8_property_10k

 8 FAILED TEST(S)
```

Direct run rc=8. Focused ctest rc=8:

```
1/1 Test #151: test_iems_pf_fault ...............***Failed    0.00 sec
0% tests passed, 1 tests failed out of 1
```

Raw: `/tmp/p5-03c-pf-fault-verify/red-build.log`, `red-direct.log`,
`red-ctest.log`.

### Green (`65dbec74`)

Build rc=0, direct run rc=0, focused ctest rc=0:

```
1/1 Test #151: test_iems_pf_fault ...............   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1
```

The direct run prints every case:

```
[A1] q=10 enabled=1 meter=1 pcs=1 -> {status=0, q_cmd=5, dispatch=1, zero=0} | expect {status=0, q_cmd=5, dispatch=1, zero=0}
[A2] q=0.80000000000000004 enabled=1 meter=1 pcs=1 -> {status=0, q_cmd=0, dispatch=1, zero=0} | expect {status=0, q_cmd=0, dispatch=1, zero=0}
[A3] q=0.5 enabled=1 meter=1 pcs=1 -> {status=2, q_cmd=0, dispatch=0, zero=1} | expect {status=2, q_cmd=0, dispatch=0, zero=1}
[A3] q=0.50000009999999995 enabled=1 meter=1 pcs=1 -> {status=0, q_cmd=0, dispatch=1, zero=0} | expect {status=0, q_cmd=0, dispatch=1, zero=0}
[A4] q=10 enabled=0 meter=0 pcs=0 -> {status=0, q_cmd=5, dispatch=1, zero=0} | expect {status=0, q_cmd=5, dispatch=1, zero=0}
[A5] q=0 enabled=1 meter=1 pcs=1 -> {status=2, q_cmd=0, dispatch=0, zero=1} | expect {status=2, q_cmd=0, dispatch=0, zero=1}
[A6] q=0 enabled=0 meter=1 pcs=1 -> {status=1, q_cmd=0, dispatch=0, zero=1} | expect {status=1, q_cmd=0, dispatch=0, zero=1}
[A7] q=NaN enabled=1 meter=1 pcs=1 -> {status=3, q_cmd=0, dispatch=0, zero=0} | expect BAD_CONFIG, 0, 0, 0
[A8] property 10k: ramp=6897 zero_disabled=1512 zero_recovered=405 zero_stay=1186 violations=0 | expect 0 violations, every class exercised
[  PASSED  ] 8 test(s).
```

Raw: `/tmp/p5-03c-pf-fault-verify/green-build.log`, `green-direct.log`,
`green-ctest.log`, `final-ctest.log`.

## Hand-derived expectations (written before implementation, not from a run)

Constants from the ticket and `iems_pf_safety.h`: threshold and ramp factor
both 0.50, floor `|q_new| < 0.50 -> 0`.

| Vector | Derivation | Expected | Observed |
| --- | --- | --- | --- |
| A1 | `|10| > 0.50`; `10 * 0.5 = 5.0`; `|5.0| >= 0.50` keeps | STAY, q 5.0, dispatch, no zero | `q_cmd=5` |
| A1 negative | symmetric: `-10 * 0.5 = -5.0` | STAY, q -5.0, dispatch, no zero | `q_cmd=-5` |
| A2 | `|0.8| > 0.50`; `0.8 * 0.5 = 0.4`; `|0.4| < 0.50` -> 0; still a ramp tick | STAY, q 0, dispatch, no zero | `q_cmd=0, dispatch=1` |
| A2 negative | `-0.8 * 0.5 = -0.4` -> 0 | STAY, q 0, dispatch | `q_cmd=0` |
| A3 at boundary | `|0.5| > 0.50` is false, so the zero branch runs; all conditions true | RECOVERED, q 0, no dispatch, zero | `status=2, zero=1` |
| A3 above boundary | `|0.5000001| > 0.50`; `0.5000001 * 0.5 = 0.25000005`; `< 0.50` -> 0, ramp tick | STAY, q 0, dispatch, no zero | `dispatch=1, status=0` |
| A4 | ramp arm precedes the enabled check (v3 `break`) | disabled q=10 -> STAY, q 5.0, dispatch | `q_cmd=5, status=0` |
| A5 | zero branch, enabled true; `meter && pcs` -> RECOVERED; one bit false -> STAY | RECOVERED / STAY | matches |
| A6 | zero branch, `!enabled` -> DISABLED before recovery | DISABLED | `status=1` |
| A7 | NULL or non-finite `q_cmd_model` -> BAD_CONFIG only | BAD_CONFIG, q 0, no dispatch, no zero | `status=3` |

A8 property: 10000 deterministic inputs (fixed seed 20261128, curated
boundaries plus uniform `[-100, 100]`) compared against a reference model
written directly from the ticket rules, plus the stated invariants:
`dispatch <=> |q| > 0.50`, `zero_feedback <=> |q| <= 0.50`,
`|q_cmd| <= 0.5 * |q|` on ramp ticks, status in
{STAY, DISABLED, RECOVERED}, DISABLED implies `!enabled`, RECOVERED implies
`enabled && meter_ok && pcs_ok`, and dispatch implies STAY. 0 violations;
all four classes exercised.

## Mutations (A9)

Each mutation was applied to the committed implementation, built, run red,
then restored with `git checkout -- cmd/iems/iems_pf_fault.c`, rebuilt and
run green (8/8, rc=0).

| # | Mutation | Target | Observed red | Red rc | Restored |
| --- | --- | --- | --- | --- | --- |
| a | ramp factor `0.5` -> `0.75` | A1 | `q=10 -> q_cmd=7.5, expect 5`; 5 failed | 5 | 8/8 green, rc=0 |
| b | drop the `|q_new| < 0.50 -> 0` floor | A2 | `q=0.8 -> q_cmd=0.4, expect 0`; 4 failed | 4 | 8/8 green, rc=0 |
| c | move the enabled check before the ramp | A4 | `q=10 enabled=0 -> {DISABLED, 0, dispatch=0}, expect {STAY, 5, dispatch=1}`; 2 failed | 2 | 8/8 green, rc=0 |
| d | recovery checks `meter_ok` only | A5 | `meter=1 pcs=0 -> RECOVERED, expect STAY`; 2 failed | 2 | 8/8 green, rc=0 |

Raw logs: `/tmp/p5-03c-pf-fault-verify/mutation-{a-factor-075,b-no-zero-floor,
c-enable-first,d-recovery-meter-only}.log`, their `-build.log` and
`-restored.log` files, and `mutation-summary.log`.

## Guards (A10)

| Guard | rc | Final line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

Raw: `/tmp/p5-03c-pf-fault-verify/guard-*.log` and `guard-rc.txt`.

## Verification verdict

AGENTS.md `/verify` form. Proposition: for every finite `q_cmd_model`, the
step returns the ticket's `{status, q_cmd, dispatch, zero_feedback}`.

- Baseline (red stub `fff7e0d6`): focused test 0/8, ctest rc=8.
- Treatment (green `65dbec74`): focused test 8/8, ctest rc=0, property 0
  violations, four independent mutations each turn the targeted vector red.

Verdict: `VERIFIED` for the five-column spec, with raw artifacts above. The
expected values were hand-derived from the ticket and v3 before the green
implementation; the independent derivations are the A1/A2/A3 rows.

## Deviations and residuals

- Diff is 378 added lines (header 68, implementation 33, tests 273, CMake 4),
  above the ticket's `<250` expectation. The test file carries eight vector
  groups, per-case input/decision logging and the 10k reference oracle; no
  gate enforces the number. The implementation itself is 33 lines.
- A3's `q=0.5000001` is a ramp tick whose halved value `0.25000005` falls
  under the 0.50 floor, so the dispatched command is 0. The test pins
  `dispatch=1, STAY, zero_feedback=0` and `q_cmd=0`, which is the exact
  reading of ticket rule 3; the ticket's "-> 斜坡" names the branch, not a
  nonzero output.
- The harness has no literal `/verify` command; the AGENTS.md
  baseline/treatment protocol above is the executed form.
- This file replaces the tracked PF-cycle `verify.md` inherited from
  `cd114148`, as the task requires this slice's evidence at the worktree
  root; the PF-cycle evidence remains in git history.
- `COVERAGE=ON` emits a libgcov "overwriting profile data" warning when a
  binary is rerun after a relink. It is build-artifact noise; the final green
  and mutation runs delete `*.gcda` first and show no warning.
- No existing module was modified; the only shared dependency is the
  read-only `iems_pf_apply_factor`.
- Not run, per the ticket's non-goals: full ctest, other gates, ASAN/UBSAN,
  v3 trace parity, coordinator/app wiring, FAULT state execution.
