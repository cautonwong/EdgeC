# P5-03e-C1 EV/PCS producer port and fake

Unit goal. Give the strategy consumer a consumer-defined, read-only view of the
EV total power and the per-PCS P/online snapshot, with missing data expressed by
valid/ts and never by a fabricated 0, and prove the boundary with a
deterministic fake. The real producers (C3/C4) and the c19rt/observe wiring
(C2a) are out of scope; the observe path stays byte-for-byte unchanged.

Spec. `/home/power/worktrees/migration/w1-specs-2026-12-01.md` P5-03e-C1
(five columns) and `/home/power/worktrees/migration/iems-followup-wbs-2026-11-30.md`
section 7. Baseline main `09cb2384`. Worktree
`/home/power/worktrees/c1-ev-producer-port`, branch `worktree-P5-03e-C1`. Build
root `/tmp/edgec-build/c1-ev-producer-port`. Not pushed, not merged; no other
worktree, `/home/edge/EdgeC` or test-platform was touched.

## Five-column spec (copied from the W1 spec)

| Column | Content |
| --- | --- |
| 业务规则 | 消费者定义不可变快照端口，提供 EV 总功率与每 PCS P/online；缺数据用 valid/ts 表达，不用 0 冒充；opaque ctx；fake 注入测试。端口只读，不引入控制写。 |
| 不变量 | 消费方不做 IO；缺失≠0；fake 确定性；端口无写口；现 observe 行为不变。 |
| 可观测输出 | 端口头与 fake；valid/ts 语义测试；observe 现有 6 样本路径不变。 |
| 验收判据 | valid=false/过期/缺失用例；fake 覆盖 EV 总功率与每 PCS 数据；focused 测试与 evidence。 |
| 非目标 | 真实 EV/PCS producer（C3/C4）；c19rt 接线（C2a）；pile 写（C2b）；控制写。 |

## Data shapes

- `iems_ev_power_snapshot_t { double p_ev_kw; uint64_t ts_ms; bool valid; }`.
  `p_ev_kw` is EV total power in kW, positive consumption; it is data only when
  `valid` is true. `ts_ms` is the producer's monotonic millisecond stamp; 0
  means never written.
- `iems_pcs_snapshot_t { uint8_t pcs_id; double p_kw; bool online; uint64_t
  ts_ms; bool valid; }`. `p_kw` uses the internal PCS contract positive
  discharge / negative charge, the same sign as `iems_system_sample_t.pcs_p_kw`.
- `iems_ev_input_port_t { void *ctx; read_ev_power; read_pcs; }`. The two
  callbacks are the only members; `ctx` is opaque and owned by the producer.
- `iems_pcs_reading_t { iems_pcs_snapshot_t pcs[8]; size_t count; bool
  all_online; bool any_pcs_online; }`.
- `iems_ev_input_status_t { OK, MISSING, STALE, BAD_INPUT }`.

The WBS shape carries `ts_ms`; the parent brief also requires `valid`, so a
producer can say "no measurement" without inventing a timestamp or a 0 value.
Both checks are applied once at the consumer boundary.

## Design fork and decisions

Two whole-shape candidates were compared before implementation:

- A. Two consumer reads, one per producer callback (chosen).
  `iems_ev_input_read_ev_power` and `iems_ev_input_read_pcs` mirror the ops,
  keep EV and PCS failures independent for C2a, and derive the two PCS online
  flags in one place. Cost: C2a combines two statuses.
- B. One combined read returning EV plus PCS under one status (rejected).
  A missing EV would also invalidate a fresh PCS roster; C2a's own spec
  distinguishes an empty producer from a producer timeout and needs the parts
  independently.
- C. Snapshot getters returning producer-owned pointers (rejected). Aliasing
  producer state breaks the immutable-snapshot requirement, and the WBS
  forbids copying the process-static descriptor pattern.

Decisions:

1. Naming. The header and implementation are `iems_ev_input_port.h/.c` per the
   WBS's `how` alternative; the test target keeps the WBS name
   `test_iems_runtime_port`.
2. Empty PCS roster is MISSING. Returning OK would make `all_online`
   vacuously true over zero rows and let a consumer believe the fleet is up.
3. A reported `count > cap` is BAD_INPUT, checked before any copy. The producer
   was given the cap; a larger report is a contract violation, not a snapshot.
4. Offline is data, not missing. A fresh, valid row with `online = false` is
   part of the roster; `all_online` goes false and `any_pcs_online` follows the
   other rows. Only `valid = false`, `ts = 0`, an error rc or an out-of-age
   row fail the read.
5. Finiteness and EV non-negativity are not checked here. The WBS makes
   `iems_samples_build` (finite and >= 0) the downstream boundary, so this
   port does not duplicate it; a NaN or negative value passes through to be
   rejected there.
6. The port has no instance state and no allocation. The fake is caller-owned
   test state in `tests/test_iems_runtime_port.c`; the port value holds the
   fake's ctx and the two callbacks.
7. Non-OK leaves `*out` untouched, so a consumer can keep its previous reading
   (or an INVALID beat) without a 0 substitute.

## Independent expected values

Expected values come from the spec, not from a run of the implementation:

- EV total: three piles 10.0 + 12.5 + 7.5 = 30.0 kW.
- Freshness: the spec rule is `now_ms - ts_ms <= max_age_ms` with
  `ts_ms <= now_ms` (same rule as `iems_strategy_samples.c:29`). At now 10000
  and max_age 3000, ts 7000 is age 3000 and accepted; ts 6999 is age 3001 and
  STALE; ts 10001 is future and STALE.
- Missing: `valid = false` with a leftover 0.0 total must be MISSING, not
  OK/0; ts 0 and producer rc -1 are also MISSING.
- PCS flags: two online rows give all_online true/any true; one offline row
  gives all false/any true; both offline give false/false; one invalid,
  zero-ts or out-of-age row fails the whole roster.
- Cap: two rows written into a three-row buffer with cap 2 leave the third row
  untouched; cap 1 makes the producer return non-zero and write nothing.

## Files

- `cmd/iems/iems_ev_input_port.h` (new): snapshot shapes, ops, statuses,
  reading, read contracts.
- `cmd/iems/iems_ev_input_port.c` (new): consumer-side validation and PCS flag
  derivation.
- `cmd/iems/CMakeLists.txt`: add the implementation to `iems_app_lib`.
- `tests/test_iems_runtime_port.c` (new): deterministic fake, all scenarios.
- `tests/CMakeLists.txt`: register `test_iems_runtime_port`.

## Commits

- Red `f8a047ed`: the header, a `BAD_INPUT` stub, the CMake registration and
  the full test file. The build is rc 0 and 8 of 11 cases fail, so the red is
  assertion red, not a compile error.
- Green `a332d28d`: the consumer-side boundary in `iems_ev_input_port.c`;
  11/11 pass.
- Evidence: this file (follow-up commit).

## Commands and raw output

All commands ran from `/home/power/worktrees/c1-ev-producer-port`; logs are in
`/home/power/worktrees/logs/c1-ev-producer-port/`. `LD_LIBRARY_PATH` is the
worktree's `.local/linux-x86_64/lib`.

```sh
cmake -S /home/power/worktrees/c1-ev-producer-port \
  -B /tmp/edgec-build/c1-ev-producer-port -GNinja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc 0; configure.log ends "Build files have been written to: ..."

cmake --build /tmp/edgec-build/c1-ev-producer-port \
  --target test_iems_runtime_port -j2
# red build rc 0; red-build.log ends [497/497] Linking C executable ...

LD_LIBRARY_PATH=... /tmp/edgec-build/c1-ev-producer-port/tests/test_iems_runtime_port
# red test rc 8; 11 run, 3 passed, 8 failed (red-test.log):
#   test_ev_power_total_and_fresh_boundary, test_ev_power_stale_and_future,
#   test_ev_power_missing_is_not_zero, test_pcs_all_online,
#   test_pcs_offline_is_data_not_missing, test_pcs_missing_and_stale_rows,
#   test_pcs_count_over_cap_rejected, test_fake_deterministic_and_copied

cmake --build /tmp/edgec-build/c1-ev-producer-port \
  --target test_iems_runtime_port test_iems_strategy_samples \
           test_iems_strategy_host test_iems_app_observe -j2
# green build rc 0; green-build.log has 10 steps and no warning:/error: line

LD_LIBRARY_PATH=... ctest --test-dir /tmp/edgec-build/c1-ev-producer-port \
  -R '^(test_iems_runtime_port|test_iems_strategy_samples|test_iems_strategy_host|test_iems_app_observe)$' \
  --output-on-failure
# ctest rc 0; 100% tests passed, 0 failed out of 4 (green-ctest.log)

# Direct binaries, one rc each:
#   test_iems_runtime_port     rc 0, [ PASSED ] 11 test(s).
#   test_iems_strategy_samples rc 0, [ PASSED ] 8 test(s).
#   test_iems_strategy_host    rc 0, [ PASSED ] 8 test(s).
#   test_iems_app_observe      rc 0, [ PASSED ] 14 test(s). (path unchanged)
```

## Mutation table

Each mutation is applied to the green tree, the target rebuilds, the test
binary runs, then `git checkout -- cmd/iems/iems_ev_input_port.c` restores the
committed file and the restore rebuild/run is green again. Logs are
`/home/power/worktrees/logs/c1-ev-producer-port/mutation-<id>-{build,test,restore-build,restore-test}.log`.

| Id | Mutation | Observed red | Failing case |
| --- | --- | --- | --- |
| m1 | drop the `!valid || ts == 0` check so a missing EV snapshot is OK | test rc 1; `0 != 1` | `test_ev_power_missing_is_not_zero` |
| m2 | drop the age half of the freshness check (old ts accepted) in both reads | test rc 2; `0 != 2` twice | `test_ev_power_stale_and_future`, `test_pcs_missing_and_stale_rows` |
| m3 | force `all_online = true` so an offline row is counted | test rc 1; `out.all_online is not false` | `test_pcs_offline_is_data_not_missing` |
| m4 | drop the per-row `!valid` check so an invalid row is data | test rc 1; `0 != 1` | `test_pcs_missing_and_stale_rows` |
| m5 | drop the empty-roster check so count 0 is OK | test rc 1; `0 != 1` | `test_pcs_missing_and_stale_rows` |

Every restore rebuilt rc 0 and ran rc 0 with `[ PASSED ] 11 test(s).`; the
worktree was clean afterwards. The WBS's suggested "snapshot as a mutable
pointer" mutation has no site here: the port returns values, not pointers, and
the reading is copied. M4 and M5 substitute as the fourth and fifth mutations,
and the copy property itself is pinned by
`test_fake_deterministic_and_copied`.

## Guard results

All rc 0 on the green tree; logs are
`/home/power/worktrees/logs/c1-ev-producer-port/guards/<name>.log`.

| Guard | rc | Last line |
| --- | --- | --- |
| `check_iems_command_egress.py` | 0 | `✅ [IEMS_COMMAND_EGRESS] 9 allowed egress occurrence(s); no bypass` |
| `check_iems_command_egress.py --selftest` | 0 | `SELFTEST PASS 8/8 negative cases rejected; baseline rc=0` |
| `check_no_dynamic_memory.py` | 0 | `✅ [ZERO_DYNAMIC_MEMORY_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_caller_allocated_storage.py` | 0 | `✅ [CALLER_ALLOCATED_STORAGE_GUARD] ... verified cleanly.` |
| `check_stack_usage.py` | 0 | `✅ [STACK_USAGE_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_build_warnings.py --log green-build.log` | 0 | `✅ [BUILD_WARNING_GUARD] No new violations. 0 tracked debt item(s) remain pinned.` |
| `clang-format --dry-run --Werror` (3 files) | 0 | no output |

The egress guard is the read-only proof: the new module adds no
`edge_api_write_tag`, `edge_api_write_tag_ex` or `edge_api_raw_io` reference;
the count is the pre-existing 9 allowed occurrences.

## Residuals and deviations

- **真实 producer 未接，仅 fake 端口。** C3 (EV total) and C4 (per-PCS) own
  the real producers; this slice links none. C2a owns the observe wiring; this
  slice does not touch `iems_app_observe.c` and its 14 tests pass unchanged
  with `p_ev_kw = 0.0` and `all_online/any_pcs_online = true`.
- WBS live box skipped. The WBS asks for a real strategy host tick with the
  fake, but that requires the C2a observe wiring the dispatch brief excludes;
  no host step was manufactured in this slice. This is the deviation to note
  at review.
- WBS "非法值" is implemented as `valid = false`, `ts = 0`, an error rc or a
  count contract violation. Numeric finiteness and EV non-negativity are not
  checked here; the WBS Build bullet makes `iems_samples_build` the downstream
  boundary, so a NaN or negative passes this port and is rejected there.
- WBS "snapshot as a mutable pointer" mutation has no site: snapshots are
  values copied to the caller. M4 (per-row valid) and M5 (empty roster)
  substitute; `test_fake_deterministic_and_copied` pins the copy property.
- Empty roster = MISSING and `count > cap` = BAD_INPUT are decisions beyond
  the WBS text; the rationale is in Design fork decisions 2 and 3.
- Naming deviation: the header/implementation are `iems_ev_input_port.h/.c`
  per the WBS's `how` alternative, while the test target keeps the WBS name
  `test_iems_runtime_port` (the WBS Verify command uses that name).
- The fake is test-local (WBS: "fake producer 进测试"). C2a can reuse it or
  extract it; this slice does not add a shared fake.
- Perf skipped per WBS: the port is an O(rows <= 8) copy with no hot path
  change. Only focused tests and guards ran; the full battery is the batch
  window.
