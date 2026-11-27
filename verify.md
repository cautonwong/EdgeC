# P5-03b c9 verify: app strategy host (composition root)

Unit goal. Add a pure composition-root module that owns the five-slot group,
the SOC/PF/EV adapter contexts, copies of cfg/periods/ev_phase and the tick
clock cursor, borrows the aggregate root's coordinator, and calls
`iems_coordinator_evaluate_cycle_periods_port` exactly once per accepted beat.
The host maps the coordinator outputs and `last_group_result` into one public
DTO, so no caller can see or assemble a port, group or adapter context.

Baseline `a38a3789` (PF-fix-B merge; includes `any_pcs_online`). Worktree
`/tmp/iems-p5-03b-c9/wt`, branch `worktree-P5-03b-c9`. Not pushed, not merged,
`/home/edge/test-platform` untouched.

## Commits

- Red `a85f670a`: header, stub implementation, five tests and both CMake
  registrations. With the stub create rejecting every config, all five cases
  fail (`/tmp/p5-03b-c9-verify/red-run.log`, rc 5). The final suite (after
  the teardown and extra guard cases) was re-run against the same stub:
  `red-final-suite.log`, rc 5, all five red.
- Green `ce5cbee8`: implementation, the final test suite and this file's c9
  evidence.

## Acceptance commands and raw results

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_strategy_host -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_strategy_host' --output-on-failure
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
python3 ci/scripts/check_open_closed_plugins.py --root .
```

Configure rc 0 (`configure.log`). Build rc 0 (`final-build.log`). ctest rc 0:

```
Test project /tmp/iems-p5-03b-c9/wt/build
    Start 172: test_iems_strategy_host
1/1 Test #172: test_iems_strategy_host ..........   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1
```

Direct binary: 5/5 (`impl-run.log`).

| Guard | rc | Log |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | guard-check_no_dynamic_memory.log |
| check_stack_usage.py | 0 | guard-check_stack_usage.log |
| check_alloc_null.py | 0 | guard-check_alloc_null.log |
| check_component_boundary.py | 0 | guard-check_component_boundary.log |
| check_plane_isolation.py | 0 | guard-check_plane_isolation.log |
| check_open_closed_plugins.py | 0 | guard-check_open_closed_plugins.log |

All logs live in `/tmp/p5-03b-c9-verify/`.

Production diff: `cmd/iems/iems_strategy_host.h` 134 lines,
`cmd/iems/iems_strategy_host.c` 202 lines (plus two-line CMake
registrations). The test file is not counted.

## A1 five-slot golden, hand calculation

Inputs: SOC debounce 2000 ms, active 20, inactive 25, charge 10; PF target
0.97, deadband 0.02, p_min 2.5, cycle 2 s, start delay 2 s, live
reactive_mode 1, q_avail 50, one unit weight 1 / p_max 100; EV max_load 1000,
expansion_start 800, ratio 1, min 16, max 500, trip delay 2 s; grid 800,
Q 300, pf 0.9, s_kva 800, cp 1.5, SOC 19%.

- t=1000. SOC 19 < active 20 -> INACTIVE -> PENDING_ON, so the SOC slot is
  IDLE and economic P = -100. EV cp 1.5 trips the latch, elapsed 0 < 2000 ->
  WAITING with target 0 and has_ev true. PF core's first beat goes
  DISABLED -> STANDBY, q_last 0 -> Q = 0.
- t=3000. SOC pending elapsed 3000-1000 = 2000 >= 2000 -> ACTIVE,
  P = -charge = -10. EV elapsed 2000 >= 2000 -> TRIGGERED, target
  floor((1000-800)*1) = 200, has_ev true. PF is out of band
  (|300*+1| > qt = 800*tan(acos(0.97)) = 200.7), starts the 2 s deviation
  timer, so Q = 0.
- t=5000. PF elapsed 5000-3000 = 2000 >= 2000 -> RUNNING, first cycle:
  q_load_estimate = 300 + 0 = 300; q_target = clip(300, +-(200.7-0.30)) =
  200.4; ff = 99.6; gain_eff = clip(1.5*sqrt(acos(0.9)/acos(0.97)), 0.3, 1.0)
  = 1.0; q_fb = 1.0*(300-200.4)*0.30 = 29.88; m = (99.6+29.88)/2 = 64.74;
  clip to q_avail 50; ramp 50*0.03 = 1.5 -> Q = 1.5. SOC keeps -10, EV keeps
  200/true.

Observed (`impl-run.log:4-6`):

```
A1 t=1000 P=-100.000000 Q=0.000000 PV=0.000000 EV=0.000000 has_ev=1 group=0 adopted=1
A1 t=3000 P=-10.000000 Q=0.000000 PV=0.000000 EV=200.000000 has_ev=1 group=0 adopted=1
A1 t=5000 P=-10.000000 Q=1.500000 PV=0.000000 EV=200.000000 has_ev=1 group=0 adopted=1
```

`group=0` is IEMS_STRAT_OK; `adopted=1` is p_adopted. PV stays 0 because
anti-reverse is inactive at grid 800 and the coordinator falls back to p_pv.

## A3 PF pacing, hand calculation

PF cycle 2 s, SOC/EV off, 100 ms beats t=1000..7000 (t=0 is rejected by the
monotonic guard). The adapter advances the core only when
now - last_step >= 2000:

- 1000: first beat, DISABLED -> STANDBY, Q = 0.
- 1100..2900: hold beats, Q = q_cmd_model = 0.
- 3000: WAITING_START (deviation timer started at 3000, elapsed 0), Q = 0.
- 3100..4900: hold beats, Q = 0.
- 5000: RUNNING, first command ramp 1.5 (same arithmetic as A1), Q = 1.5.
- 5100..6900: hold beats, Q = 1.5.
- 7000: core advances, but the gate holds (now_s 8 - hold_since_s 6 <
  hold_s 3), so Q = cycle.q_cmd_model = 1.5.

Observed (`impl-run.log:63-65,84`): Q 0 through 4900, 1.5 at 5000, 5100 and
7000. The adapter's "pf:hold" reason is not part of the host output DTO, so
the test can only observe the held Q; the reason is covered by
`test_iems_pf_strategy`.

## A2 guards and zero-call evidence

The coordinator has no call counter. A rejected beat is proved to make zero
coordinator calls by snapshotting the whole coordinator before the call and
asserting byte identity after it, with tick values that differ from the last
accepted beat (a call would rewrite p_grid_kw and the window state). The
test also prefills `out` with 0xA5 and asserts it is untouched.

Cases: NULL cfg; EV phase max < min; EV phase ratio NaN; period_count 25;
beat_ms 99; SOC active > inactive; SOC charge NaN; PF target NaN; count 1
with periods NULL; coord NULL; EV cp_max 0; EV threshold NaN; now 0;
now == last; now < last; pf_unit_count 1 with units NULL; pf_unit_count 1
with out NULL; second live host; re-create after destroy. All create
failures leave the whole storage zeroed (`expect_create_failure`).

## A4 cfg copy

After the t=1000 beat the caller's cfg, period table and ev_phase are
`memset` to zero; the t=3000 beat still reports P=-10 and EV=200 (the
adapter's own earlier state plus the host's copies). Observed
(`impl-run.log:87`).

## A5 result visibility and the spec discrepancy

Ticket A5 expects: empty periods + SOC off -> "economic returns IDLE" ->
group_result IDLE, p_adopted false, P target retained. That branch is not
reachable through the real modules: `iems_coordinator_strategies.c`
`economic_step` returns `IEMS_STRAT_OK` unconditionally once
`in->consumer_ctx` is non-NULL, and
`iems_coordinator_evaluate_cycle_periods_port` always sets that context. An
empty table therefore yields OK with P=0 (the c9 design report's own risk
table records this behavior: "空 periods 也返回 OK 的 0 目标"), and the group
can never return IDLE while its economic slot is present. Because rules 2
and 4 require all five slots and no external group, the host keeps the
economic slot and reports the only reachable result.

The test asserts the reachable contract: `out.group_result ==
coord.last_group_result`, `p_adopted == (group_result == OK)`, P=0 for the
empty table and P=-100 for the normal plan. Observed
(`impl-run.log:90-91`). The first half of ticket A5 needs either the
economic adapter to return IDLE on NO_PERIOD (a c4 change, out of scope) or
the host to omit the economic slot on an empty table (violates rule 4); it is
recorded as a residual.

Two smaller spec notes: tick `now_ms == 0` is rejected by rule 3, so A3's
"t=0..2000" sequence cannot start at 0; the test starts at 1000. The host
output DTO has no reason field, so A3's "reason pf:hold" is not observable
through the host.

## Mutations (all red, then restored green)

Restored file sha256 `af9376c9c1a00d99f8915ae69a214c1c329971597d8a47b5ef3a66377d11aff2`;
the final focused run above is on that file. Each mutation rebuilt rc 0 and
ran the direct binary red.

| # | Mutation | Test rc | Red cases | Log |
| --- | --- | --- | --- | --- |
| a | delete `ev.enabled = true` | 2 | A1, A4 | mutation-a-ev-enabled.log |
| b | `port.cfg = NULL` | 4 | A1, A2, A3, A4 | mutation-b-no-port-cfg.log |
| c | delete the `now_ms` monotonic guard | 1 | A2 | mutation-c-no-time-guard.log |
| d | publish EV limit 0 / false instead of coord fields | 2 | A1, A4 | mutation-d-ignore-ev-bit.log |
| e | delete `pf.enabled = cfg->pf_enabled` | 2 | A1, A3 | mutation-e-no-pf-enabled.log |

Build logs are `mutation-<name>-build.log`. Mutation (c)'s A2 failure is
`0 != -1` on the equal-now rejected beat; (e)'s A1 is Q 0 vs 1.5 at t=5000.

## Ownership and singleton

- The coordinator is borrowed. The caller must call `iems_coordinator_init`
  before create; the host never initializes, resets or frees it and destroy
  leaves it untouched.
- cfg, the period table and ev_phase are copied into the host storage at
  create. The tick borrows the PF unit/out arrays for one call only.
- The five group slots are wired once, fixed and distinct:
  SOC -> coordinator economic -> coordinator anti-rev -> PF -> EV. The EV
  slot stays when cfg disables EV so the adapter's IDLE path resets the
  phase.
- The three adapter constructors and the coordinator's economic/anti-rev
  constructors return process-static descriptors and rebind `self` on every
  call. A second live host would silently retarget the first host's slots,
  so a file-scope owner pointer rejects the second create before any
  constructor runs. destroy clears the owner before zeroing the storage, so
  the same storage (or another) can be created again. The rejected second
  create is shown not to disturb the live host (A2: the first host still
  produces P=-10 afterwards).
- Tests use per-test teardown to release the owner even when an assertion
  fails, so one red case cannot poison the rest.

## Residuals

- Ticket A5's empty-period IDLE/p_adopted=false/P-retained branch is
  unreachable without changing the c4 economic adapter or dropping the
  economic slot; see above.
- `p_adopted` is therefore always true through the host today; it becomes
  meaningful only when a non-OK group result is reachable.
- The host's `beat_ms` is validated and stored but not enforced; step only
  enforces strict monotonicity, so the caller owns the cadence.
- Coverage noise: with `COVERAGE=ON`, rerunning the binary prints
  `libgcov ... overwriting an existing profile data` on stderr; it is not a
  test failure and was removed before the ctest run recorded above.
