# P5-03b c20 verify: 8005 single-writer sink (v3 auto semantics)

Unit goal. The 8005 PCS command gets one writer: `iems_node_apply_pcs_command`
is the only execution write path, it runs the existing safety ladder, applies
the tag contract and the rating/direction clamps, and records one command
producer. Island/MPC stops being a second 8005 producer. North/operator 8005
downlinks are rejected in auto and counted per source. This slice builds the
sink and the guard with `write_enable=false` by default; it does not enable
execution writes.

Ticket. `/home/edge/migration/p5-03b-c20-c10-write-arbitration-2026-11-29.md`
(v3 auto semantics; no operator decision, no lease). v3 source was read
read-only at `/home/edge/iems_v3`.

Baseline `5661d012` (batch 3 integration tip). Worktree
`/tmp/iems-p5-03b-c20-c10-write-arbitration/wt`, branch
`worktree-P5-03b-c20-c10-write-arbitration`. Not pushed, not merged.
`/tmp/iems-integration`, `/home/edge/EdgeC` and `/home/edge/test-platform`
untouched.

## Commits

- Red `9c32c9fa`: command/source/stats types, `write_enable` setter and the
  sink contract as stubs, A0/A2-A11 acceptance tests, the new guard selftest
  case. Focused binary: 13 tests run, 12 failed, 1 passed
  (`test_stats_null_guards` passes trivially because the stub returns -1).
  Guard `--selftest` rc=1: the new `execution_port_outside_sink` case is not
  detected.
- Green `fec6d507`: sink, dispatch fix, operator rejection, emergency bypass,
  pipeline retirement, matrix retirement, guard rules and fixtures, doc sync.
- Test pin `f37b3c42`: A3c pins the 8005 tag contract above the node rating
  (800 kW node, 600 kW command -> 500).
- Fix `61ddd8c7`: the deadband baseline is the value actually written, so a
  converging ramp is re-sent; A3b pins the repeated request.
- This evidence file is the tip commit; the handback carries its SHA.

## Change files

```
ci/scripts/check_iems_command_egress.py            +147 -4
cmd/iems/iems_driver_adapter.c                       +2 -5
cmd/iems/iems_node.c                               +178 -39
cmd/iems/iems_node.h                                +78 -2
cmd/iems/iems_north_adapter.h                        +3 -3
cmd/iems/iems_strategy_exec_io.h                     +4 -2
cmd/iems/matrix/test_protection.py                   +2 -30
docs/design/NORTHBOUND_ARCHITECTURE.md               +5 -4
tests/CMakeLists.txt                                 +2 -0
tests/guards/fixtures/bad_iems_command_egress/cmd/iems/rogue.c      +7
tests/guards/fixtures/good_iems_command_egress/cmd/iems/iems_node.c +11
tests/test_iems_execution_port.c                     +3 -4
tests/test_iems_pcs_sink.c                         +507
13 files changed, 949 insertions(+), 93 deletions(-)
```

`git diff --stat 5661d012..61ddd8c7`; the evidence commit adds this file only.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1, command record | `iems_pcs_command_t` in `iems_node.h`: source, seq, ts_ms, p_kw, valid_mask (`P` bit), ttl_ms, group_result. PCS_P only; 正放负充 kW |
| Rule 2, one sink | `iems_node_apply_pcs_command`: clamp tag range, one `iems_node_dispatch_power`, one execution write, dispatch publishes the one 8005 shadow |
| Rule 2, dispatch defects | dispatch takes `iems_pcs_dispatcher.last_total_dispatched_kw` (ramp/split), clamps `max_pcs_power_kw`, and reports `pcs_ctrl.current_active_kw` after the configured-direction clamp |
| Rule 3, sources | auto accepts STRATEGY only; OPERATOR/ISLAND rejected with `IEMS_WRITE_DENIED_NOT_OWNER` and counted; SAFETY is the one bypass; no ControlMode/manual state added |
| Rule 4, failures | invalid mask/NaN/Inf -> -106; group_result != OK -> -107; shadow -> -100; write_enable false -> -102; stale -> -103; no route -> -104; deadband -> -105; watchdog/fire/BMS L3 -> dispatch writes 0, sink executes 0 |
| Rule 5, route/clamp | caller passes the DB route `(bus, slave, proto)`; incomplete route rejected; tag range from `iems_get_tag_meta(8005)` (-500..500); max_pcs clamp in dispatch |
| Rule 6, pure | source/enable/shadow/stale/group/route/deadband decisions are one function over the command record; only the sink touches the execution port |
| Invariant, one write | accepted STRATEGY beat: one dispatch, one execution write, one shadow publish; SAFETY same shape with p=0 |
| Invariant, producer record | `iems_pcs_command_stats_t` per source accepted/rejected/dropped plus last source/seq/ts and last applied kW |
| Invariant, safety first | source/enable gates precede; dispatch safety ladder precedes any plant write |
| Invariant, rejections hold | rejected/fire/watchdog ordering: fire/BMS/watchdog write 0 by policy; stale/deadband/operator never change 8005 |
| Invariant, shadow | sink shadow check precedes everything: zero execution, 8005 bytes unchanged |
| A1 static guard | `check_iems_command_egress.py`: `execution.write_tag(` only in `cmd/iems/iems_node.c`; a statically-8005 call only inside the sink; the 8005 `pipe_msg_init_scalar` only in `_iems_node_publish_pcs_control`; two new selftest negatives and both fixtures updated |
| A11 island/MPC | `island_protection` pipeline removed from `s_iems_pipelines`; matrix 4.2 retired; A11 asserts no pipeline stage carries 8005 |

## Independent expectation derivation

Values below come from the spec and existing contracts, not from a run of the
new code.

- A3c (tag contract): the 8005 metadata row is `{min=-500, max=500}`
  (`iems_driver_adapter.c`); spec rule 5 says clamp the tag range. A node whose
  `max_pcs_power_kw` is 800 receiving 600 must therefore write 500: 600 > 500,
  and the node rating only widens the plant clamp, not the point contract.
- A3 (c17 residual): the test sets the PCS controller discharge limit to
  450 kW. A 480 kW command passes the tag (±500) and max_pcs (500) clamps, and
  `iems_pcs_exec_pq_control` clamps 480 to 450. The reported `out_actual_kw`
  and the 8005 shadow must both be 450, not the pre-clamp 480.
- A9 (deadband): |100.4 - 100| = 0.4 < 0.5 -> dropped; |100.6 - 100| = 0.6
  >= 0.5 -> write; the same 100.6 at +1000 ms hits the heartbeat -> write.
- A5 (stale): ttl 3000 ms; ts = now - 3001 -> age > ttl -> reject and keep the
  previous 8005 bytes.
- A2 (one write): one command produces exactly one execution call carrying
  `IEMS_TAG_PCS_CONTROL` and the dispatched value.

## Red evidence (`9c32c9fa`)

```
$ cmake --build build --target test_iems_pcs_sink -j4      # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pcs_sink
[  PASSED  ] 1 test(s).
[  FAILED  ] test_a0_write_disabled_by_default
[  FAILED  ] test_a2_strategy_command_is_one_write
[  FAILED  ] test_a3_tag_and_direction_clamps
[  FAILED  ] test_a3_invalid_and_ramp_split
[  FAILED  ] test_a4_shadow_keeps_8005_and_zero_exec
[  FAILED  ] test_a5_stale_command_holds_last_value
[  FAILED  ] test_a6_group_result_gates_write
[  FAILED  ] test_a7_safety_writes_zero_until_reset
[  FAILED  ] test_a8_incomplete_route_rejected
[  FAILED  ] test_a9_deadband_and_heartbeat
[  FAILED  ] test_a10_north_rejected_strategy_still_single_writer
[  FAILED  ] test_a11_island_pipeline_retired
12 FAILED TEST(S)
rc=12
```

```
$ python3 ci/scripts/check_iems_command_egress.py --selftest
SELFTEST FAIL case=execution_port_outside_sink missing ['FAIL execution.write_tag cmd/iems/rogue.c:2'], got []
SELFTEST FAIL 1 baseline/negative check(s) did not hold
rc=1
```

The A3c tag case and the deadband ramp case were added after green as test
pins (`f37b3c42`, `61ddd8c7`); the red commit predates them.

## Green evidence (`61ddd8c7` + this commit)

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
$ cmake --build build --target test_iems_pcs_sink test_iems_execution_port test_iems_node \
    test_iems_shadow_gate test_iems_strategy_exec_io test_iems_app_observe \
    test_iems_app_observe_app test_mpc_dispatcher test_iems_full_stack -j4   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R \
    'test_iems_pcs_sink|test_iems_node|test_iems_execution_port|test_iems_shadow_gate|test_iems_strategy_exec_io|test_iems_app_observe|test_mpc_dispatcher|test_iems_full_stack' \
    --output-on-failure
100% tests passed, 0 tests failed out of 9
rc=0
```

Per-binary cmocka counts (raw `tests: N test(s) run` / `[ PASSED ] N`):

| Target | run | passed |
| --- | --- | --- |
| test_iems_pcs_sink | 14 | 14 |
| test_iems_node | 14 | 14 |
| test_iems_execution_port | 5 | 5 |
| test_iems_shadow_gate | 9 | 9 |
| test_iems_strategy_exec_io | 7 | 7 |
| test_iems_app_observe | 13 | 13 |
| test_iems_app_observe_app | 17 | 17 |
| test_mpc_dispatcher | 1 | 1 |
| test_iems_full_stack | 1 | 1 |

The c10 observe sentinel still holds: `test_iems_app_observe` A7 asserts the
8005 bytes are unchanged after the observe beat (delta 0), and the app tests
pass.

```
$ ./build/tests/test_iems_pcs_sink
c20 pipelines=3; island producer retired
c20 ramp split 200 -> 150.0 (units 75.0+75.0)
[  PASSED  ] 14 test(s).
```

## Guard results

```
check_no_dynamic_memory      rc=0  No new violations
check_stack_usage            rc=0  No new violations
check_alloc_null             rc=0  No violations
check_component_boundary     rc=0  clean (baseline owners: none)
check_plane_isolation        rc=0  No new violations
check_open_closed_plugins    rc=0  No new violations
check_single_responsibility  rc=0  All files and functions respect bounds
check_composition_root_budget rc=0 clean (16 roots; cmd/iems/iems_app.c untouched at 601)
```

Egress guard (A1):

```
$ python3 ci/scripts/check_iems_command_egress.py --root .
PASS execution.write_tag cmd/iems/iems_node.c:465
PASS IEMS_TAG_PCS_CONTROL cmd/iems/iems_node.c:227
✅ [IEMS_COMMAND_EGRESS] 10 allowed egress occurrence(s); no bypass
rc=0
$ python3 ci/scripts/check_iems_command_egress.py --selftest
SELFTEST PASS baseline rc=0 (10 allowed occurrences)
SELFTEST PASS case=execution_port_outside_sink rc=1 FAIL execution.write_tag cmd/iems/rogue.c:2
SELFTEST PASS case=pcs_publish_outside_helper rc=1 FAIL IEMS_TAG_PCS_CONTROL cmd/iems/publisher.c:2
SELFTEST PASS 8/8 negative cases rejected; baseline rc=0
rc=0
$ python3 ci/scripts/check_iems_command_egress.py --root tests/guards/fixtures/good_iems_command_egress
✅ 10 allowed egress occurrence(s); no bypass   rc=0
$ python3 ci/scripts/check_iems_command_egress.py --root tests/guards/fixtures/bad_iems_command_egress
FAIL execution.write_tag cmd/iems/rogue.c:2 only cmd/iems/iems_node.c may hold the execution port
FAIL IEMS_TAG_PCS_CONTROL cmd/iems/rogue.c:6 only _iems_node_publish_pcs_control may publish 8005
rc=1
```

Logs: `/tmp/p5-03b-c20-guards/`, `/tmp/p5-03b-c20-green-guard-live.log`,
`/tmp/p5-03b-c20-green-guard-selftest.log`.

## Mutations (8/8 red)

Driver `/tmp/p5-03b-c20-verify/run_mutations.py`, logs in
`/tmp/p5-03b-c20-verify/mutations/`. Each row applies one source edit,
rebuilds `test_iems_pcs_sink`, runs it (or the guard selftest), restores the
file, and must see rc!=0; the final restored run is green.

| # | Mutation | Target | rc | Test that went red |
| --- | --- | --- | --- | --- |
| 1 | remove the `write_enable` gate | sink | 1 | test_a0_write_disabled_by_default |
| 2 | accept OPERATOR at the source gate | sink | 1 | test_a10_north_rejected_strategy_still_single_writer |
| 3 | report `permitted_kw` instead of the PCS post-clamp value | dispatch | 1 | test_a3_tag_and_direction_clamps |
| 4 | discard the dispatcher ramp result | dispatch | 1 | test_a3_invalid_and_ramp_split |
| 5 | reduce the deadband to zero | sink | 1 | test_a9_deadband_and_heartbeat |
| 6 | remove the sink shadow gate | sink | 1 | test_a4_shadow_keeps_8005_and_zero_exec |
| 7 | remove the tag clamp (positive side) | sink | 1 | test_a3_tag_contract_beats_rating |
| 8 | disable the guard's PCS sink rule | guard | 1 | `--selftest` baseline + negatives fail |

`restored_green_rc=0` after the battery; `git status --porcelain` empty.

## Decisions

1. **Clamp placement.** The 8005 tag contract (-500..500) is enforced at the
   sink ingress; `max_pcs_power_kw` and the PCS configured-direction clamp stay
   in `iems_node_dispatch_power`. The full command path applies both, while a
   direct `iems_node_dispatch_power` call keeps c17's 800 kW acceptance on an
   800 kW node. A3c pins the ingress contract; A3 pins the direction clamp.
2. **Safety bypass.** `IEMS_PCS_SOURCE_SAFETY` skips `write_enable` and the
   deadband so emergency trip keeps its pre-existing 0 write and shadow 0; all
   strategy execution stays off by default. This is the "safety/emergency is
   the only bypass" rule, and it is the only source that bypasses the switch.
3. **Route.** The sink takes the resolved `(bus, slave, proto)` like the north
   adapter's `iems_control_submit`; it rejects any incomplete route. No node
   route port was added, so `iems_app.c` and its composition-root budget are
   untouched. The c19 producer resolves `iems_poll_task_route` before calling.
4. **Island/MPC retirement.** The `island_protection` pipeline was removed
   rather than repointed, because no advisory tag exists in the catalog yet.
   The MPC stage code and its unit test remain for a future advisory slice.
5. **Deadband baseline.** The baseline is the last value actually written, not
   the request, so a ramp/clamp that is still converging is re-sent on the
   next beat (fix `61ddd8c7`).
6. **group_result in the record.** The command carries the upstream
   `iems_strategy_result_t`; a non-OK result is a rejected command (A6), so a
   stale group decision cannot silently become a setpoint.
7. **North/operator rejection.** `iems_node_write_tag` for 8005 is routed
   through the sink as OPERATOR, which rejects and counts in auto. The north
   adapter needs no code change; the accepted ack becomes ok=0.

## Residuals (intentional deferrals marked)

1. **Execution writes stay off.** `write_enable` defaults false and nothing in
   this slice enables it; no producer calls the sink yet. Opening it requires
   the c18b/c19 real inputs and a composition-root switch. (Intentional.)
2. **ControlMode/manual gap.** There is no mode state, so operator/remote 8005
   is always rejected in this slice. The next slice adds `ControlMode` and
   manual/remote acceptance; no lease was added, matching v3. (Intentional.)
3. **No advisory channel.** Island/MPC has no 8005 write anymore, but its
   advisory/limit output is not published anywhere. A dedicated advisory tag is
   future work. (Intentional.)
4. **Shadow producer/feedback distinction.** The command winner is recorded in
   the node stats, but the DataHub 8005 message itself still has no producer
   field; a poll feedback sample and a command share the same slot. 8005 is both
   command and feedback by design; distinguishing them in the shadow is a
   follow-up.
5. **A10 is an interleaving test.** The node is single-loop (uv), so the test
   alternates north and strategy calls rather than using threads; no locks were
   added. A real multi-thread probe belongs to a slice that changes the node's
   threading contract.
6. **Static guard limits.** `execution.write_tag` tag arguments are resolved
   syntactically; a call that passes a variable equal to 8005 at runtime is not
   flagged. The command path itself rejects every non-strategy source, and the
   generic `iems_node_write_tag` path is tag-parameterized, so the remaining gap
   is a future refactor of that generic path, not a live second writer.
7. **Full battery, ASAN/UBSAN/TSAN matrix and arch gates not run** here, per
   the task. The main thread runs them after merge. Focused ctest and the eight
   guards are green in this worktree.
8. **`iems_strategy_exec_io` maps to 8005** now fail at `iems_node_write_tag`
   with `IEMS_WRITE_DENIED_NOT_OWNER`; the header documents it. No current map
   targets 8005.
