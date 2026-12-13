# P5-03e-C2a c19rt read-only observe wiring

Unit goal. Wire the observe beat through the C1 consumer-defined
`iems_ev_input_port_t`: a deterministic fake producing 12.5 kW must make the
tick's `p_ev_kw` follow, missing or stale producer data must fail the beat
(never a fabricated 0), and no control write path is added.

Spec. The dispatch cites a P5-03e-C2a five-column table in
`/home/power/worktrees/migration/w1-specs-2026-12-01.md`; that file carries
only A1, D2 and C1, and C1 lists c19rt wiring (C2a) as a non-goal. The slice
contract used here is WBS section 8 `c19rt 只读接线（P5-03e-C2a）` in
`/home/power/worktrees/migration/iems-followup-wbs-2026-11-30.md` plus the C1
port contract in `docs/evidence/P5-03e-c1-producer-port/verify.md`. Baseline
main `c6756539`. Worktree `/home/power/worktrees/iems-c2a-c19rt`, branch
`fix/iems-c2a-c19rt`, build root `/tmp/edgec-build/iems-c2a`, code commit
`9be98c81`. Not pushed, not merged; no other worktree, `/home/edge/EdgeC` or
test-platform was touched.

## Five-column spec (WBS section 8 + C1 port contract)

| Column | Content |
| --- | --- |
| 业务规则 | observe tick 在 `iems_samples_build` 前读 producer 快照；fake 注入 12.5 kW 时 `p_ev_kw` 跟随；读失败走现有 `sample_invalid` 路径，不用 0 冒充；端口只读，无控制写。 |
| 不变量 | observe 仍只读；缺失≠0、缺失≠离线；默认启动 `p_ev` 0、sample 状态不变；fake 确定性；组合根只接线一次。 |
| 可观测输出 | tick `p_ev_kw`；`[IEMS-OBSERVE]` 日志 `p_ev=` 字段；`sample_invalid` 计数；focused 测试。 |
| 验收判据 | fake 12.5 kW 跟随；missing/stale/producer 错误无效且零 host 步；PCS 真实离线与缺失区分；focused ctest 与守卫。 |
| 非目标 | 真实 EV/PCS producer（C3/C4）；C2b pile 写与 hub step；控制写；app 级 fake 注入接口。 |

## Design decisions and assumptions

1. **Spec location.** No C2a five-column table exists in
   `w1-specs-2026-12-01.md`; the table above is derived from the WBS section 8
   bullets and the C1 columns, taking the smallest behavior that satisfies
   both. Recorded here as the slice assumption.
2. **Producer presence.** `iems_observe_init` copies an
   `iems_ev_input_port_t` by value. A zero port (both callbacks NULL) is the
   empty producer: `p_ev_kw` 0.0 and `all_online`/`any_pcs_online` true, so
   the default boot keeps the pre-C2a placeholders. A wired callback is read
   every tick.
3. **Missing is not 0.** When a producer is wired, any non-OK EV or PCS read
   (`MISSING`, `STALE`, `BAD_INPUT`) takes the existing `sample_invalid`
   path: `sample_invalid++`, no host step, zero tick/output. The C1 port
   leaves `*out` untouched on non-OK, so no leftover value is used.
4. **PCS online.** `any_pcs_online` follows the fresh roster. `all_online`
   stays true because C2a wires only `any_pcs_online`. A fresh offline row is
   data (`any` false), while a missing roster fails the beat instead of
   claiming offline (avoids pushing PF into FAULT).
5. **Independent callbacks.** A port may wire EV only, PCS only, or both; a
   PCS-only port keeps the `p_ev` 0 placeholder because no EV producer is
   configured. This mirrors the C1 decision to keep EV and PCS failures
   independent.
6. **Battery log term.** With `p_ev` now non-zero, the log's battery value is
   `load - grid - pv + p_ev`; with the empty producer it is unchanged.
7. **Read-only.** The port has no write, dispatch or publish member; no such
   call was added (egress guard below is the static proof).

## Files

- `targets/iems/app/iems_app_observe.h`: ctx gains `iems_ev_input_port_t
  ev_port`; init takes the port by value; docs updated.
- `targets/iems/app/iems_app_observe.c`: init copies the port; tick reads
  EV/PCS before `iems_samples_build`, maps non-OK to `sample_invalid`, and
  feeds `p_ev_kw`/`any_pcs_online`.
- `targets/iems/app/iems_app.c`: composition root injects the zero (empty)
  producer.
- `targets/iems/app/iems_app_lifecycle.c`: `[IEMS-OBSERVE]` prints `p_ev` and
  derives battery power with the `p_ev` term.
- `tests/test_iems_app_observe.c`: deterministic fake EV/PCS producer and
  four C2a cases; existing init calls carry the zero port.
- `tests/test_iems_app_observe_app.c`: default boot asserts the zero port and
  `p_ev=0.000` in the log line.

## Commands and raw results

All commands ran from `/home/power/worktrees/iems-c2a-c19rt`; logs are in
`/home/power/worktrees/logs/iems-c2a/`. `LD_LIBRARY_PATH` is the worktree's
`.local/linux-x86_64/lib`.

```sh
PATH=/home/edge/EdgeC/.venv/bin:$PATH cmake -S . -B /tmp/edgec-build/iems-c2a \
  -GNinja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc 0 (configure.log, reconfigure.log). The sandbox proxy blocks the pip
# bootstrap in scripts/setup_env.sh, so the existing kconfig venv in the main
# checkout was put on PATH read-only; no file under /home/edge/EdgeC was written.

cmake --build /tmp/edgec-build/iems-c2a --target test_iems_app_observe \
  test_iems_app_observe_app test_iems_strategy_samples test_iems_strategy_host -j2
# rc 0, no warning:/error: line from the touched sources (final-build.log)

LD_LIBRARY_PATH=... ctest --test-dir /tmp/edgec-build/iems-c2a \
  -R '^(test_iems_app_observe|test_iems_app_observe_app|test_iems_strategy_samples|test_iems_strategy_host)$' \
  --output-on-failure
# rc 0; 4/4 passed (final-ctest.log)
```

Direct binaries (final-direct-*.log):

| Binary | rc | Result |
| --- | --- | --- |
| `test_iems_app_observe` | 0 | `[ PASSED ] 18 test(s).` |
| `test_iems_app_observe_app` | 0 | `[ PASSED ] 19 test(s).` |
| `test_iems_strategy_samples` | 0 | `[ PASSED ] 8 test(s).` |
| `test_iems_strategy_host` | 0 | `[ PASSED ] 8 test(s).` |

New cases in `test_iems_app_observe`:

- `test_c2a_ev_power_follows_fake`: fake 12.5 kW, fresh ts 900 at now 1000;
  `p_ev_kw` 12.5, `p_load_kw` -3.5 (10 + 2 - 3 - 12.5), host stepped.
- `test_c2a_ev_missing_is_invalid_not_zero`: valid false with leftover 99.0,
  ts 0, and producer rc -1 each give `SAMPLE_INVALID`, zero tick/output, no
  host step; the 99.0 never reaches the tick.
- `test_c2a_ev_stale_is_invalid`: age 3001 fails, age exactly 3000 (the C1
  `<=` rule) is accepted, future ts fails.
- `test_c2a_pcs_missing_and_offline`: a fresh offline row gives
  `any_pcs_online` false with `all_online` true and `p_ev` still used; a
  missing/zero-ts row fails the beat instead of reporting offline.

## Mutation table

Mutations were applied to the green tree, the target rebuilt, the binary run,
then the file restored from a /tmp backup. Logs are
`/home/power/worktrees/logs/iems-c2a/mut-<id>-{build,test}.log`.

| Id | Mutation | Observed red |
| --- | --- | --- |
| m1 | skip the EV read (`true ||` in place of the NULL/read check) so missing becomes 0 | test rc 4; all 4 C2a cases |
| m2 | treat a non-OK producer status as valid (invert `== IEMS_EV_INPUT_OK` to `!=`) | test rc 4; all 4 C2a cases |
| m3 | force `any_pcs_online = true` | test rc 1; `test_c2a_pcs_missing_and_offline` |
| m4 | hardcode `p_ev_kw = 0.0` | test rc 3; follows, stale and PCS cases |

Every restore rebuilt rc 0 and ran 18/18 (`restore-build.log`,
`restore-test.log`); the worktree diff was byte-identical to the committed
file afterwards.

## Guard results

| Guard | rc | Last line |
| --- | --- | --- |
| `check_doc_references.py --root .` | 0 | `guard-doc-references.log` |
| `check_iems_command_egress.py` | 0 | `✅ [IEMS_COMMAND_EGRESS] 9 allowed egress occurrence(s); no bypass` |
| `check_iems_command_egress.py --selftest` | 0 | `SELFTEST PASS 8/8 negative cases rejected; baseline rc=0` |
| `check_global_state_placement.py --root . --selftest` | 0 | `✅ [SELFTEST_PASS] ...` |
| `check_global_state_placement.py --root . --build /tmp/edgec-build/iems-c2a` | 1 (environment) | `missing object for tools/edgeos-backup/main.c` |

The egress guard is the read-only proof: this slice adds no
`edge_api_write_tag`, `edge_api_write_tag_ex` or `edge_api_raw_io` reference.
The global-state live run is not a code finding: the focused build leaves 421
of 879 compile-command objects unbuilt, and the guard already skips
`targets/` (its `SKIP_SOURCE_PREFIXES`), so it does not scan this slice's
files. The selftest covers the guard logic.

## Residuals and deviations

- **No real producer linked.** C3/C4 are non-goals; the composition root
  injects the zero port. The 12.5 kW path is proven at the observe-tick level
  and the lifecycle prints that same `result.tick.p_ev_kw`; an end-to-end app
  log with 12.5 cannot be produced without an injection hook, which C2a does
  not add. The default app log is asserted as `p_ev=0.000`.
- **No app-level fake injection API.** Adding one would be a new interface
  owned by C3/C4; the WBS live box is deferred until a producer is wired.
- **all_online stays true**, as allowed by the WBS ("保持 true 还是派生，在
  spec 里写清"); C2b can derive it when PF arrays are wired.
- **Naming.** The WBS lists `cmd/iems/...`; this tree keeps the app under
  `targets/iems/app/`, so those paths were edited instead. No new files.
- **Formatting.** clang-format 14 dry-run flags pre-existing lines in the
  touched files (the base tree is not format-14 clean) and `ci/` has no
  clang-format gate; no whole-file reformat was done, keeping the diff
  surgical.
