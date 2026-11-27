# P2-04a-s2 verification

Unit: real DataHub/node IO adapter for the strategy-execution bridge, slice s2.
Ticket: `/home/edge/migration/p2-04a-s2-datahub-io-2026-11-27.md`.
Worktree: `/tmp/iems-p2-04a-s2/wt`.
Branch: `worktree-P2-04a-s2`, base `worktree-P2-04a-s1` `93f8af5f`.

The unit turns a real `iems_node_t` into the s1 bridge's `iems_strategy_exec_io_t`:
app shadows in, product control tags out. No composition-root wiring, no mapping
config, no arbitration.

| Commit | Purpose |
| --- | --- |
| `6511c5ca71e3073ffa96ce9a2db8c4991b6da0b0` | Red: contract header, stub, A1-A6 tests, CMake targets |
| `0bbb0ee959fea319e0e78161b217b7349b748ee6` | Green: implementation |
| this commit | Evidence: verify.md replaces the s1 slice's evidence file |

Final tree state: clean. Only s2 files changed against the s1 base
(`cmd/iems/iems_strategy_exec_io.{h,c}`, `tests/test_iems_strategy_exec_io.c`,
`cmd/iems/CMakeLists.txt`, `tests/CMakeLists.txt`, `verify.md`). s1 files are
untouched: `iems_strategy_exec.{h,c}` do not appear in the diff and the s1 test
still passes. Diff size: 407 added lines, 313 of them the test. The ticket
expects under 400 and asks for `/interrogate` only above about 500.

Raw logs are in `/tmp/p2-04a-s2-verify/`.

## Commands run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_strategy_exec_io test_iems_strategy_exec -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_strategy_exec_io|test_iems_strategy_exec' --output-on-failure
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

Only the focused targets and the five ticket guards ran. No full ctest, no arch
gates, no ASAN, no fanalyzer, nothing outside this worktree. Builds use `-j2`
because the machine is shared.

## Expected values from the spec

These are derived from the ticket's five-column spec, not from a run of the
implementation.

| Port input | Expected port result | Source |
| --- | --- | --- |
| Shadow at handle 1024: SCALAR, tag_id 1024, quality 0, value 42.5, ts 1_500_000_000 ns | `IO_OK`, value 42.5, ts_ms 1500 | A1 plus "ts / 1000000ULL"; independent check 1_500_000_000 / 1_000_000 = 1500 |
| No shadow at the handle (zeroed slot) | `IO_FAILED`, out params untouched | A2; a zeroed slot has type 0, not SCALAR |
| quality 1 (bad), quality 2 (uncertain) | `IO_FAILED`, out params untouched | A2 plus quality mapping 0 good / 1 bad / 2 uncertain |
| `type != PIPEMSG_TYPE_SCALAR` | `IO_FAILED`, out params untouched | A2 |
| `msg.tag_id != handle.value` | `IO_FAILED`, out params untouched | A2 |
| `iems_node_write_tag` returns 0 | `IO_OK` | A3 |
| `iems_node_write_tag` returns -100 (`IEMS_WRITE_DENIED_SHADOW`, shadow gate) | `IO_DENIED`, fake execution port never called | A4 |
| `iems_node_write_tag` returns -3 | `IO_FAILED`, port called once | A5 |
| Bridge tick with fresh 42.5 at now 10000 ms, deadband 0 | `WROTE`, one fake port call with 42.5 | A6 |
| Same sample on the next tick | `SKIPPED_DEADBAND`, no call | A6 plus s1 decision order |
| Changed value 43.0 with ts 8999 ms at now 10000 ms, stale_after_ms 1000 | `SKIPPED_STALE`, no call, `entry.value == 43.0` (read succeeded) | A6; 10000 - 8999 = 1001 > 1000, and the change proves freshness, not deadband, rejected it |

The fake execution port records `(bus_id, slave_id, tag_id, value, proto,
on_done)`. A3 wants `(3, 7, 7, 42.5, "ModbusRTU", NULL)`. See Deviations for
the ticket's `device=0` field.

## Red evidence (commit 6511c5ca)

Build rc=0, so the stub compiles and the tests fail by name. Raw output from
`/tmp/p2-04a-s2-verify/red-test.log`:

```text
1/1 Test #140: test_iems_strategy_exec_io .......***Failed    0.00 sec
[  ERROR   ] --- io.read_app_point != NULL is not true
[  FAILED  ] test_a1_read_scalar_shadow_ns_to_ms
[  FAILED  ] test_a2_read_rejects_bad_shadow
[  FAILED  ] test_a3_write_records_command_on_real_node
[  FAILED  ] test_a4_shadow_gate_maps_to_denied
[  FAILED  ] test_a5_port_failure_maps_to_failed
[  FAILED  ] test_a6_end_to_end_bridge_over_real_node
[       OK ] test_create_null_returns_empty_ports
[==========] tests: 7 test(s) run.
[  PASSED  ] 1 test(s).
[  FAILED  ] tests: 6 test(s), listed below:
...
0% tests passed, 1 tests failed out of 1
```

`ctest` rc=8. The one passing test is the create contract (NULL node or storage
returns NULL ports), which the stub already satisfies; it would fail a stub that
returned usable ports.

## Green evidence (commit 0bbb0ee9)

Build rc=0. Focused `ctest` rc=0 (`/tmp/p2-04a-s2-verify/green-test.log`):

```text
1/2 Test #139: test_iems_strategy_exec ..........   Passed    0.00 sec
2/2 Test #140: test_iems_strategy_exec_io .......   Passed    0.00 sec

100% tests passed, 0 tests failed out of 2
```

Direct binaries (`/tmp/p2-04a-s2-verify/green-direct.log`): s2 test 7/7 passed,
rc=0; s1 test 8/8 passed, rc=0.

## Mutation evidence (A7)

Each mutation was applied to `cmd/iems/iems_strategy_exec_io.c`, the target was
rebuilt, the test binary was run, the file was restored with `git checkout --`,
rebuilt and rerun green. The log for each holds the mutation diff, the failing
names and both `rc` values.

| Mutation | Red test(s) | Red rc | Restored green |
| --- | --- | --- | --- |
| a. accept `quality != 0` (drop the check) | test_a2_read_rejects_bad_shadow | 1 | 7/7 passed, rc=0 |
| b. map -100 to FAILED (drop the DENIED branch) | test_a4_shadow_gate_maps_to_denied | 1 | 7/7 passed, rc=0 |
| c. swap bus/slave in the write call | test_a3_write_records_command_on_real_node, test_a6_end_to_end_bridge_over_real_node | 2 | 7/7 passed, rc=0 |
| d. skip the tag_id match | test_a2_read_rejects_bad_shadow | 1 | 7/7 passed, rc=0 |

Logs: `/tmp/p2-04a-s2-verify/mutation-a.log`, `-b.log`, `-c.log`, `-d.log`.

## Guard evidence

Raw output `/tmp/p2-04a-s2-verify/guards.log`:

```text
=== check_no_dynamic_memory ===
✅ [ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
rc=0
=== check_stack_usage ===
✅ [STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
rc=0
=== check_alloc_null ===
✅ [ALLOC_NULL_GUARD] No violations.
rc=0
=== check_component_boundary ===
✅ [COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
rc=0
=== check_plane_isolation ===
✅ [PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
rc=0
```

## Deviations and interpretations

1. **A3's `device=0` is not observable at the execution port.** The injected
   `iems_execution_port_t.write_tag` signature has no `device_id` parameter.
   `device_id` only selects the node's DataHub slot before the port call.
   The test asserts every field the port can see and the adapter passes
   `map->device_id` at its single `iems_node_write_tag` call site.
2. **Positive `rc` maps to FAILED.** The ticket says "other negative values ->
   FAILED"; the implementation maps any nonzero other than -100 to FAILED.
   `iems_node_write_tag` documents `rc != 0` as failure and today returns only
   0, -1, -2, -3, -4 and -100, so a positive value cannot occur. If the
   verifier wants the literal negative-only form, no test or behavior changes.
3. **A2 "no shadow" is tested through the zeroed slot.** An unwritten DataHub
   slot reads back as a zeroed message (type 0), which the type check rejects.
   The test asserts FAILED for an unseeded handle, which is the same path as a
   read error for this adapter.
4. **A6 stale input.** Ticket says "shadow ts is now - 1001". The test uses
   now_ms 10000 and a shadow ts of 8_999_000_000 ns (8999 ms), so the gap is
   1001 ms > 1000 ms. The value also changed from 42.5 to 43.0, and the test
   asserts `entry.value == 43.0`, to prove the read succeeded and only the
   freshness rule suppressed the write.
5. **Diff is 407 added lines**, just over the ticket's under-400 expectation
   and below the about-500 `/interrogate` trigger. The test is 313 of those.
6. **verify.md replaces the s1 slice's evidence file in this stacked tree.**
   The s1 file stays on `worktree-P2-04a-s1` and in `/tmp/iems-p2-04a-s1/wt`,
   matching the convention of the other stacked slices.

## Residuals

- Not wired into `main.c` / `iems_app.c`; no mapping table, config or
  arbitration. Those stay with s3, c3, P5-01c and P0-04a.
- `iems_node_write_tag` also mirrors the control value into the node's DataHub
  shadow. That is real node behavior, not the adapter's; tests do not assert
  the mirror.
- Coverage is the focused unit plus the four mutations. No full ctest, ASAN,
  fanalyzer or arch gates, per the ticket and the night-batch instruction.
