# P2-04a-s1 verification

Unit: strategy output to execution command bridge, slice s1.
Ticket: `/home/edge/migration/p2-04a-s1-strategy-exec-bridge-2026-11-27.md`.
Worktree: `/tmp/iems-p2-04a-s1/wt`.
Branch: `worktree-P2-04a-s1`, base `feat/iems` `58c2998b`.

| Commit | Purpose |
| --- | --- |
| `1e117b633c16d8975456fa16e8051a9ef0a92741` | Red: contract header, failing stub, A1-A7 tests, CMake targets |
| `04ed11e1243a942d8de361584745d76fd9ee0519` | Green: implementation |
| `29a681cd486868d9e89bf2d640f519d2c40688e2` | Test hardening: exact deadband equality boundary for A8(d) |

Final tree state: clean at `29a681cd`. Raw logs are in `/tmp/p2-04a-s1-verify/`.

## Commands run

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_strategy_exec test_iems_app_host_ports -j2
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_strategy_exec|test_iems_app_host_ports' --output-on-failure
python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
```

Only the focused targets and the five ticket guards ran. No full ctest, no arch gates, no ASAN, no fanalyzer, nothing outside this worktree.

## Red evidence (commit 1e117b63)

The stub compiles, so the build is green and the tests fail by name. Raw output from `/tmp/p2-04a-s1-verify/red-test.log`:

```text
1/1 Test #139: test_iems_strategy_exec ..........***Failed    0.00 sec
[==========] tests: Running 8 test(s).
[ RUN      ] test_a1_basic_write_and_deadband_boundary
[  ERROR   ] --- (nil) == (nil)
[   LINE   ] --- /tmp/iems-p2-04a-s1/wt/tests/test_iems_strategy_exec.c:113: error: Failure!
[  FAILED  ] test_a1_basic_write_and_deadband_boundary
...
[  PASSED  ] 0 test(s).
[  FAILED  ] tests: 8 test(s), listed below:
[  FAILED  ] test_a1_basic_write_and_deadband_boundary
[  FAILED  ] test_a2_stale_missing_and_timestamp_bounds
[  FAILED  ] test_a3_first_tick_explicit_zero
[  FAILED  ] test_a4_heartbeat_boundary
[  FAILED  ] test_a5_create_rejects_invalid_configs
[  FAILED  ] test_a6_denied_vs_failed_retry
[  FAILED  ] test_a7_property_oracle
[  FAILED  ] test_tick_argument_errors

 8 FAILED TEST(S)

0% tests passed, 1 tests failed out of 1
```

`ctest` rc=8. Build rc=0 (`/tmp/p2-04a-s1-verify/red-build.log`).

## Green evidence (commit 29a681cd)

Build rc=0. Focused `ctest` rc=0:

```text
5:2/2 Test #139: test_iems_strategy_exec ..........   Passed    0.01 sec
7:100% tests passed, 0 tests failed out of 2
```

Direct run of `build/tests/test_iems_strategy_exec`, rc=0 (`/tmp/p2-04a-s1-verify/final-direct-strategy-exec.log`):

```text
[==========] tests: Running 8 test(s).
[       OK ] test_a1_basic_write_and_deadband_boundary
[       OK ] test_a2_stale_missing_and_timestamp_bounds
[       OK ] test_a3_first_tick_explicit_zero
[       OK ] test_a4_heartbeat_boundary
[       OK ] test_a5_create_rejects_invalid_configs
[       OK ] test_a6_denied_vs_failed_retry
[       OK ] test_a7_property_oracle
[       OK ] test_tick_argument_errors
[==========] tests: 8 test(s) run.
[  PASSED  ] 8 test(s).
```

The A1 per-tick log shows the decisions in order:

```text
tick now=1000 src=50.000000 -> WROTE value=50.000000 wrote=1 port_rc=0
tick now=1001 src=50.000000 -> SKIPPED_DEADBAND value=50.000000 wrote=0 port_rc=0
tick now=1002 src=50.400000 -> SKIPPED_DEADBAND value=50.400000 wrote=0 port_rc=0
tick now=1003 src=50.410000 -> WROTE value=50.410000 wrote=1 port_rc=0
tick now=1004 src=50.000000 -> WROTE value=50.000000 wrote=1 port_rc=0
tick now=1005 src=50.000000 -> SKIPPED_DEADBAND value=50.000000 wrote=0 port_rc=0
tick now=2000 src=50.000000 -> WROTE value=50.000000 wrote=1 port_rc=0
tick now=2001 src=50.500000 -> SKIPPED_DEADBAND value=50.500000 wrote=0 port_rc=0
tick now=2002 src=50.500000 -> WROTE value=50.500000 wrote=1 port_rc=0
```

A9: `test_iems_app_host_ports` still passes, 4/4. Its `test_host_ports_old_name_resolution` case, which contains the product-point publish rejection `assert_string_equal(reason, "denied_scope")` (`tests/test_iems_app_host_ports.c:805`), reports `[       OK ]` (`/tmp/p2-04a-s1-verify/final-direct-app-host-ports.log`). This unit does not duplicate that coverage.

## Expected values derived from the spec

These values come from the ticket's business rules, not from a run of the implementation.

Write decision, in order: read port non-OK, then freshness, then `!have_last`, then `|value - last_value| > deadband`, then `heartbeat_ms > 0 && now_ms - last_write_ms >= heartbeat_ms`. The write value is always the sample just read.

| Case | Derivation | Expected |
| --- | --- | --- |
| First write | `have_last == false`, read OK, fresh | WROTE, value = sample |
| Explicit zero | first sample is 0, `have_last == false` | WROTE 0; 0 is a command, not missing data |
| Read port non-OK | `read_app_point != IO_OK` | SKIPPED_STALE, no write, reported value 0 |
| Stale boundary | `stale_after_ms=1000`, `now=5000` | `ts=4000`: `5000-4000=1000`, `1000 > 1000` false, fresh, write. `ts=3999`: `1001 > 1000`, stale. `ts=5001`: `now < ts`, stale. |
| `stale_after_ms=0` | trust the read port | old or future ts are written if the decision says write |
| Deadband strictness | `last=50`, `deadband=0.4` | `50.4 - 50 = 0.399999999999998578...` (50.4 rounds down), not `> 0.4`, so SKIPPED_DEADBAND. `50.41 - 50 = 0.410000000000003694...`, `> 0.4`, so WROTE 50.41. |
| Exact equality | `last=50.0`, `value=50.5`, `deadband=0.5` (all exact binary) | `|diff| == 0.5`, strict `>` is false, so SKIPPED_DEADBAND. `nextafter(50.5, 51.0)` has `|diff| > 0.5`, so WROTE. |
| Negative move | `last=50.41`, `value=50.0` | `|diff| = 0.41 > 0.4`, so WROTE. The band is absolute. |
| Heartbeat boundary | `last_write=1000`, `heartbeat=5000` | `5999-1000=4999 < 5000`, skip. `6000-1000=5000 >= 5000`, WROTE. Timer restarts at 6000: `10999` skip, `11000` write. |
| DENIED | DENIED records the attempt (value and time), heartbeat 0 | same value next tick is SKIPPED_DEADBAND, no retry. A changed value writes. |
| DENIED with heartbeat | denied at `now=1000`, `heartbeat=500` | `1499-1000=499 < 500`, skip. `1500-1000=500 >= 500`, retry. This pins that DENIED updated `last_write_ms`. |
| FAILED | FAILED leaves the last state untouched | same value next tick retries; success then updates the last state. |

## Acceptance mapping

| Criterion | Test case | Evidence |
| --- | --- | --- |
| A1 basic write and deadband | `test_a1_basic_write_and_deadband_boundary` | WROTE 50 with bus 1, slave 2, device 3, tag 7, proto `modbus`; 50.4 skip; 50.41 write; exact 50.5/0.5 skip; next ulp write |
| A2 missing and stale | `test_a2_stale_missing_and_timestamp_bounds` | non-OK read skips; `now-1001` and future ts skip; `now-1000` writes; `stale_after_ms=0` trusts ts |
| A3 first explicit 0 | `test_a3_first_tick_explicit_zero` | WROTE 0; same 0 next tick skipped |
| A4 heartbeat | `test_a4_heartbeat_boundary` | 4999 skip, 5000 write, reset, 10999 skip, 11000 write |
| A5 create rejection | `test_a5_create_rejects_invalid_configs` | source below app_base, dest 0/at app_base, duplicate dest, count 0/9, NULL ports, proto NULL/empty/16 chars, deadband negative/NaN/Inf; stable code strings; optional `out_error`; source reuse allowed |
| A6 DENIED and FAILED | `test_a6_denied_vs_failed_retry` | denied suppresses same-value retry; changed value writes; failed retries; denied plus heartbeat retries at 500 |
| A7 property oracle | `test_a7_property_oracle` | 10k random ticks across 3 configs, independent oracle, 0 counterexamples |
| A8 mutations | see below | 4 mutations red, then green |
| A9 guards and host ports | guards plus `test_iems_app_host_ports` | 5 guards rc=0; host ports 4/4 green |

## Mutation evidence

Each mutation was applied to `cmd/iems/iems_strategy_exec.c` at `29a681cd`, built, run with the focused test, then restored with `git checkout` and tested green again. Logs: `/tmp/p2-04a-s1-verify/mutation-*.log`.

| Mutation | Patch | Mutated ctest | Failing cases | Restored |
| --- | --- | --- | --- | --- |
| a: remove source/dest range checks | delete the `source` and `dest` reject lines in `validate()` | rc=8 | `test_a5_create_rejects_invalid_configs` (`assert_null` got a non-NULL instance) | rc=0 |
| b: ignore `stale_after_ms` | delete the timestamp freshness block in `tick()` | rc=8 | `test_a2_stale_missing_and_timestamp_bounds`, `test_a7_property_oracle` | rc=0 |
| c: DENIED does not update last state | delete `last_value`, `last_write_ms`, `have_last` updates in the DENIED branch | rc=8 | `test_a6_denied_vs_failed_retry`, `test_a7_property_oracle` | rc=0 |
| d: deadband `>` becomes `>=` | `fabs(value - last_value) >= deadband` | rc=8 | `test_a1_basic_write_and_deadband_boundary`, `test_a2...`, `test_a4_heartbeat_boundary`, `test_a6...`, `test_a7...` | rc=0 |

Raw excerpts:

```text
== mutation a ==
[  ERROR   ] --- 0x7ffcc70a19b0 != (nil)
[   LINE   ] --- .../tests/test_iems_strategy_exec.c:387: error: Failure!
[  FAILED  ] test_a5_create_rejects_invalid_configs
mutated ctest rc=8
...
100% tests passed, 0 tests failed out of 1
restored ctest rc=0

== mutation c ==
tick now=100 src=60.000000 -> DENIED value=60.000000 wrote=1 port_rc=1
tick now=101 src=60.000000 -> WROTE value=60.000000 wrote=1 port_rc=0
[  ERROR   ] --- 0 != 2
[   LINE   ] --- .../tests/test_iems_strategy_exec.c:542: error: Failure!
[  FAILED  ] test_a6_denied_vs_failed_retry
mutated ctest rc=8
restored ctest rc=0

== mutation d ==
tick now=2001 src=50.500000 -> WROTE value=50.500000 wrote=1 port_rc=0
[  ERROR   ] --- 0 != 2
[   LINE   ] --- .../tests/test_iems_strategy_exec.c:215: error: Failure!
[  FAILED  ] test_a1_basic_write_and_deadband_boundary
mutated ctest rc=8
restored ctest rc=0
```

The COVERAGE=ON build prints `libgcov profiling error ... overwriting an existing profile data with a different timestamp` when mutation rebuilds reuse `.gcda` files. It does not change the test result or the exit code.

## Guards

Raw output (`/tmp/p2-04a-s1-verify/guards.log`):

```text
===== check_no_dynamic_memory =====
✅ [ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
rc=0
===== check_stack_usage =====
✅ [STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
rc=0
===== check_alloc_null =====
✅ [ALLOC_NULL_GUARD] No violations.
rc=0
===== check_component_boundary =====
✅ [COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: none
rc=0
===== check_plane_isolation =====
✅ [PLANE_ISOLATION_GUARD] No new violations. 0 tracked debt item(s) remain pinned.
rc=0
```

## Deviations

D1. Ticket A1 says "50.5 + deadband 0.4 does not write". That contradicts business rule 2 (`|value - last_value| > deadband` writes) and A8(d), because `50.5 - 50.0 = 0.5 > 0.4`. The verifier cue "50.4 does not write, 50.41 writes" agrees with the rule. Implementation follows the rule. Options if the ticket text is authoritative instead: (i) treat 50.5 as a typo for 50.3, or (ii) change the rule. The test pins 50.4, 50.41, and the exact 50.5/0.5 pair.

D2. A5 says "stale/heartbeat non-finite" is rejected, but the ticket's data shape types both as `uint64_t`. A non-finite `uint64_t` is unrepresentable, so create cannot and does not check it. 0 keeps its documented meaning.

D3. A8(d) expects the deadband mutation to turn A1 red. The literal 50.4 pair cannot do that in binary double: `50.4 - 50` is slightly below 0.4, so `>` and `>=` agree. Commit `29a681cd` adds the exact equality pair (50.5, deadband 0.5, both exact) plus one ulp above. Mutation d now fails A1.

D4. The ticket writes `create_in(storage, cfg, out_result?)`. The stable error string required by A5 has no named parameter, so the third parameter is `const char **out_error` (optional). The header fixes the code set: `config`, `maps`, `map_count`, `io`, `source`, `dest`, `dest_duplicate`, `proto`, `deadband`. Tests assert each code exactly.

D5. The ticket expected a diff below about 500 lines. This unit adds 1097 lines (174 header, 138 implementation, 780 tests, 5 CMake). Tests dominate because A1-A7 need explicit per-tick cases and a 10k property oracle. Per the ticket, `/interrogate` applies before this branch enters `feat/iems`.

D6. Storage is a fixed 2048-byte caller buffer, as the ticket suggests. A `_Static_assert` in the .c pins `sizeof(struct iems_strategy_exec_s) <= 2048`. The internal layout stays opaque.

## Residuals

- Composition-root wiring, multi-strategy arbitration, and per-PCS allocation are out of scope (ticket non-goals). The module is not referenced from `main.c` or `iems_app.c`.
- A non-finite sample from the read port is trusted: `NaN` can be handed to the write port. The ticket does not define a policy, and the port is the boundary.
- The heartbeat test is `now_ms - last_write_ms >= heartbeat_ms` with unsigned arithmetic, as written in the ticket. A caller clock that moves backwards can underflow and trigger a write. Tests keep the clock monotonic.
- Result entries at index `>= map_count` stay zero, so their status reads as WROTE (enum value 0). The header documents that only the first `map_count` entries are meaningful.
- `entry.value` is the sample when the read port returned OK, including when the freshness check then rejects it. It is 0 when the read port returned non-OK. The header defines this where the ticket only says `{status, value}`.
- Command frames are typed port arguments. No real protocol frame bytes are compared; P0-04a is still blocked.
- The caller must keep tick single-threaded. The module has no lock, global, clock read, or allocation.

## Files

- `cmd/iems/iems_strategy_exec.h` (new): contract, data shape, error codes, storage.
- `cmd/iems/iems_strategy_exec.c` (new): pure bridge.
- `tests/test_iems_strategy_exec.c` (new): A1-A7 plus tick argument errors.
- `cmd/iems/CMakeLists.txt`: add the source to `iems_app_lib`.
- `tests/CMakeLists.txt`: add the test target.

## Fix round after dev verification (2026-11-27)

The residual "a backward caller clock can underflow the heartbeat subtraction into a spurious write" is fixed: the heartbeat clause now requires `now_ms >= last_write_ms` before subtracting. A non-monotonic caller clock yields `SKIPPED_DEADBAND`, not a write; future sample timestamps were already rejected by the staleness check.

- Red: the A4 backward-clock case failed at `tests/test_iems_strategy_exec.c:361` before the guard (`fix-red-ctest.log`).
- Green: focused 2/2 after the guard (`fix-green-ctest.log`).
- Mutation: remove `now >= last_write_ms` -> A4 fails; restore -> green (`mutation-heartbeat-underflow*.log`).
- Expected value from the spec: after a write at now=1000 with heartbeat 5000, a tick at now=500 with the same value must not write.

## Post-interrogation addendum (2026-11-27)

Two adversarial reviews (interrogate-P2-04a-s1-a/b) found no behavioral findings. They noted stale documentation and one test-strength gap, closed here:
- Added `test_create_copies_maps_and_proto`: create with a mutable map/proto, mutate both after create, tick, assert the write uses the copied bus/slave/device/tag/proto/value. Mutation (keep the caller's proto pointer) makes it red; restored green (`mutation-proto-copy*.log`).
- Corrected the test header note: the ticket's A1 now uses the exact boundary 50.5 with deadband 0.5; the 50.4/50.41 cases follow the rule.
- Corrected the module header note: a future sample timestamp is rejected by the staleness check only when `stale_after_ms > 0`; 0 trusts the read port.
- The earlier D1/residual text refers to the pre-correction ticket wording. The ticket was amended during the night; the implementation already matched the corrected rule.
