# IEMS-ARCH-D60b destroy path: event-driven child drain

Goal: `iems_app_runtime_destroy` stops busy-waiting with `usleep(10 ms)`.
The launcher and direct-spawn children are drained by the libuv loop with an
explicit deadline; SIGCHLD reaping is kept and SIGKILL is only the fallback.
The public runtime ABI is unchanged.

Baseline `fde6558e`. Worktree `/tmp/iems-arch-d60b/wt`, branch
`worktree-IEMS-ARCH-D60b`. Debt register `docs/architecture/00-debt-register.md`
D-60 (`cmd/iems/iems_app_runtime.c:603-620`); acceptance predicate
"teardown 不忙等". Not pushed, not merged, no other worktree or test-platform
touched.

Commits:

- Red: `9647129c` (tests only: the static destroy probe fails against the
  polling loop; the behavior cases pass on the old code)
- Green: `2376eaa5` (`cmd/iems/iems_app_runtime.c` only)
- Evidence: this commit

## Spec (ticket five columns)

| 栏目 | 内容 |
| --- | --- |
| 业务规则 | `iems_app_runtime_destroy` 不得用 `usleep(10ms)` 忙等。等待 launcher 子进程回收必须由事件循环驱动，设一个明确的截止时间；超过截止时间才 SIGKILL。 |
| 不变量 | destroy 路径没有 `usleep` 或等价忙等。每个 app 槽最终释放。SIGCHLD watcher 在子进程回收后才关闭。destroy 在现有约 2 秒预算内返回。 |
| 可观测输出 | destroy 耗时、存活 app 数、子进程回收与 SIGKILL 日志、zombie 数。 |
| 验收判据 | 子进程在宽限内退出时被回收，destroy 不用固定 sleep。子进程忽略 SIGTERM 时在截止时间被 SIGKILL，仍被回收。`test_iems_app_teardown` 与 `test_iems_app_runtime` 全绿。 |
| 非目标 | app 生命周期重设计、launcher 协议、start 路径、D-60c。 |

## Design note (written before the implementation)

| decision | choice | why |
| --- | --- | --- |
| wait primitive | `while (live apps) uv_run(loop, UV_RUN_ONCE)` | The loop blocks and is woken by the SIGCHLD watcher (launcher children) or the process exit callback (direct spawn). `UV_RUN_DEFAULT` would wait for the close of handles that outlive the drain, so it is not usable here. |
| deadline handle | reuse the existing `rt->stop_timer` | No new handle, no stack handle to close. `stop_all` uses immediate termination, so no `STOPPING` app owns the timer at this point. `uv_timer_start` replaces its callback and timeout. |
| kill grace | `APP_DESTROY_KILL_GRACE_MS 500` | Preserves the old attempt-50 point (`50 * 10 ms`) at which SIGKILL was sent. |
| total deadline | `APP_DESTROY_DEADLINE_MS 2000` | Preserves the old 200-attempt budget. The timer re-arms to the same deadline after the first kill, so `uv_run(UV_RUN_ONCE)` cannot block forever if a killed child never becomes reapable. |
| cached clock | `uv_update_time` before arming | `uv_now` is the loop's cached clock. A loop idle since init would otherwise fire the 500 ms grace early; the new SIGKILL case measured a 299 ms kill before this line was added. |
| SIGCHLD ownership | watcher stays active until the drain ends; `on_sigchld` unchanged | The old code already reaped `launcher_pid` with `waitpid(WNOHANG)`; closing the watcher before the drain would leak `app_runtime_t` and leave zombies. |
| deadline escape | one `LOG_WARN` with the live app count | The spec asks for the live app count as observable output; the branch is otherwise silent. |
| allocation and threads | none | One `uint64_t` field in `rt`; helpers are static. |
| ABI | unchanged | `cmd/iems/iems_app_runtime.h` has no diff. |

## Independent expectation derivation

Expected values come from the ticket's five columns and the existing libuv
contract, not from the new code.

- A child that exits on SIGTERM must be reaped before the kill grace, so the
  destroy duration tracks the exit event and no fixed sleep is added. After
  destroy, `kill(pid, 0)` must return `-1/ESRCH`; a zombie would accept the
  signal and return 0.
- A child that ignores SIGTERM must survive until the SIGKILL fallback. The
  elapsed time must therefore be at least the kill grace and at most the
  deadline. The wait must block, so process CPU time during the drain is
  near zero; a `UV_RUN_NOWAIT` spin would burn about one grace of CPU.
- The SIGCHLD watcher must close only after the drain; the watcher exists only
  when launcher mode is on (`sigchld_active`), which the focused tests do not
  exercise (see Residuals).
- The public ABI is unchanged; no exported function signature changes.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| wait is event-driven, no busy-wait | drain at `cmd/iems/iems_app_runtime.c:635-648`; `uv_run(rt->loop, UV_RUN_ONCE)` |
| explicit deadline, SIGKILL only after it | `on_destroy_kill_timer` at `:604-619`; 500 ms grace, 2000 ms deadline |
| SIGCHLD reaping kept, watcher closed after reaping | `on_sigchld` unchanged at `:130-149`; watcher close stays after the drain at `:651-655` |
| destroy within the ~2 s budget | `APP_DESTROY_DEADLINE_MS` and the re-arming timer |
| observable destroy time and live count | `fprintf` in the new test cases; `LOG_WARN` "destroy deadline reached with N app(s) still running" |
| no new thread, no dynamic memory, ABI unchanged | static helpers plus one `uint64_t` field; header untouched |

## Commands and raw output

Configure (CI flags, `.github/workflows/ci.yml:74`):

```
cmake -S . -B build -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON   (rc 0)
```

Build the focused targets (CI builds all targets; the focused set also needs
the `app-host` CTest fixture):

```
cmake --build build --target test_iems_app_runtime test_iems_app_teardown app-host -j4   (rc 0)
```

Baseline pair at `fde6558e` (`/tmp/iems-arch-d60b/ctest-base.log`, rc 0):

```
1/2 Test  #93: test_iems_app_runtime ............   Passed    3.42 sec
2/2 Test #191: test_iems_app_teardown ...........   Passed    6.24 sec
100% tests passed, 0 tests failed out of 2
```

Red at `9647129c` (tests only, old implementation). Command and ctest result
(`/tmp/iems-arch-d60b/red-ctest.log`, ctest rc 8):

```
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^test_iems_app_runtime$' --output-on-failure
```

Exactly the static probe fails; the three behavior cases already
pass on the polling loop, which is why timing alone cannot be the red:

```
destroy prompt-exit duration: 1 ms
destroy SIGTERM-ignorer duration: 516 ms, cpu 3 ms
destroy body still sleeps: sleep(10000);
[  FAILED  ] test_destroy_source_has_no_sleep
[  PASSED  ] 4 test(s).
[  FAILED  ] tests: 1 test(s), listed below:
```

Green at `2376eaa5`. Commands and result (`/tmp/iems-arch-d60b/final-ctest.log`,
rc 0):

```
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R '^(test_iems_app_teardown|test_iems_app_runtime)$' --output-on-failure
```

```
1/2 Test  #93: test_iems_app_runtime ............   Passed    4.43 sec
2/2 Test #191: test_iems_app_teardown ...........   Passed    7.09 sec
100% tests passed, 0 tests failed out of 2
```

Direct run of `build/tests/test_iems_app_runtime` with the CTest environment
(`/tmp/iems-arch-d60b/final-runtime-direct.log`, rc 0). Both reap cases and the
guard pass:

```
cd /tmp/iems-arch-d60b/wt/build/tests
EDGEC_APP_HOST_PATH=/tmp/iems-arch-d60b/wt/build/cmd/app-host/app-host \
EDGEC_ABI_PROBE_WASM=/tmp/iems-arch-d60b/wt/tests/fixtures/abi_probe.wasm \
EDGEC_FAKE_APP_HOST_PATH=/tmp/iems-arch-d60b/wt/build/tests/test_fake_app_host \
LD_LIBRARY_PATH=/tmp/iems-arch-d60b/wt/.local/linux-x86_64/lib \
./test_iems_app_runtime
```

```
destroy prompt-exit duration: 1 ms
destroy SIGTERM-ignorer duration: 503 ms, cpu 0 ms
[==========] tests: 5 test(s) run.
[  PASSED  ] 5 test(s).
```

The SIGTERM-ignoring child is reaped before destroy returns; the case asserts
`kill(pid, 0) == -1` and `errno == ESRCH`. 503 ms is the 500 ms kill grace plus
one loop wake. The process CPU time of 0 ms shows the drain blocks instead of
spinning. `test_iems_app_teardown` passed on the same tree
(`/tmp/iems-arch-d60b/final-teardown.log`, rc 0, 7.01 sec).

Incident during evidence: one pair run timed out in `test_iems_app_teardown`
(180 s). A second agent ran the same teardown binary in this worktree at the
same time (`/proc/<pid>/cwd` was this build tree); the tests bind fixed ports,
so the concurrent run collided. With no concurrent process the pair passed
twice, including the run quoted above. Separately, `/dev/shm` (64 MB, shared)
filled with orphaned 8.6 MB segments from finished test processes and one run
died with SIGBUS. Segments were inspected one by one (dead owner pid, no
`fuser` user) before deletion; only those were reclaimed. The final runs leave
no segments.

## Mutations

Every mutation was applied to `2376eaa5`, rebuilt with
`cmake --build build --target test_iems_app_runtime -j4`, run as the direct
binary with the CTest environment, and reverted with
`git checkout -- cmd/iems/iems_app_runtime.c`. Logs are
`/tmp/iems-arch-d60b/mut<N>-run.log`.

| id | mutation | expected red case | observed |
| --- | --- | --- | --- |
| M1 | insert `usleep(10000)` in the drain loop | static probe | `destroy body still sleeps: sleep(10000);`, `test_destroy_source_has_no_sleep` failed, binary rc 1 |
| M2 | `UV_RUN_ONCE` to `UV_RUN_NOWAIT` (spin, no sleep) | CPU assertion in the SIGKILL case | `cpu 469 ms` against `< 100 ms`, `test_destroy_sigkills_term_ignorer` failed, rc 1 |
| M3 | delete the SIGKILL send from the timer callback | SIGKILL case must be reaped | `destroy deadline reached with 1 app(s) still running`, `destroy SIGTERM-ignorer duration: 2000 ms`, the reap assertion failed, rc 1 |
| M4 | delete `iems_app_runtime_stop_all(rt)` | prompt case must reap from SIGTERM, not the fallback | `destroy prompt-exit duration: 509 ms` against `< 400 ms`, `test_destroy_reaps_exited_child` failed, rc 1 |
| M5 | move the SIGCHLD stop/close before the drain | launcher teardown must leave no zombie | survived: 5/5 pass. The focused cases use `EDGEC_LAUNCHER=0`, so the watcher is inactive and no test covers launcher mode |
| M6 | remove the deadline condition and re-arm forever | stuck child must not exceed 2 s | survived: 5/5 pass. A SIGKILLed child always signals, so only a child stuck in uninterruptible sleep would expose the missing bound |

M3 leaves its SIGTERM-ignoring child alive after the test process exits. The
orphan was identified by `/proc/<pid>/cwd` (this build tree) and killed with
SIGKILL; its leaked shm segment was removed after the usual dead-owner check.

## Guards

Six guards relevant to the changed C files, plus the composition-root budget,
run on the final tree with `python3 ci/scripts/<guard>.py --root .`
(`/tmp/iems-arch-d60b/guard-<guard>.log`):

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_composition_root_budget.py | 0 | clean. 16 root(s). (pre-existing shrink warnings for `iems_north_listener.c` and `dcu_north_adapter.c`) |

## Residuals

- Launcher mode is not exercised by the focused tests. They run with
  `EDGEC_LAUNCHER=0`, so the SIGCHLD watcher is inactive and the drain relies
  on libuv's own child watcher through `on_process_exit`. The launcher path
  keeps the same `on_sigchld` and the watcher close stays after the drain, but
  mutation M5 survives the suite. A privileged launcher test is the follow-up
  if the launcher drain needs runtime coverage.
- The hard 2 s bound is only observable when a SIGKILLed child never signals.
  That needs a child in uninterruptible sleep, which is not reproducible in a
  test. M6 shows the infinite-deadline mutation survives. The re-arming timer
  in the code is the structural bound.
- If the deadline is reached with a child still unreapable, destroy returns and
  frees `rt` while that app slot leaks, exactly as the old 2 s loop did. The
  new warning reports the live count. Freeing the slot safely needs the loop
  torn down first and is out of scope.
- The old polling implementation passes the same three behavior cases, because
  SIGCHLD can arrive before its first `UV_RUN_NOWAIT` and the 10 ms quantum is
  below the timing thresholds. The deterministic regression catch is the
  static probe, which asserts the invariant "no sleep in the destroy body".
- One pair run timed out from a concurrent duplicate teardown run, and one run
  hit a full `/dev/shm` from orphaned segments. See the incident note above;
  the final pair passed with no concurrent test.
- No full ctest, no sanitizer run, no full battery, per the focused-only
  boundary. `test_iems_app_runtime` already had a CTest environment pointing
  at `app-host` without a target dependency; the focused build adds `app-host`
  explicitly and this diff does not change that dependency.
- Nothing was pushed or merged; no other worktree or test-platform was touched.

## Files changed

Production:

- `cmd/iems/iems_app_runtime.c` (drain, deadline timer, one field)

Tests:

- `tests/test_iems_app_runtime.c` (static probe, prompt-exit and SIGKILL
  cases, CPU assertion, fixture helpers)
- `tests/fake_app_host.c` (`EDGEC_FAKE_IGNORE_SIGTERM` mode)
- `tests/CMakeLists.txt` (`IEMS_APP_RUNTIME_SOURCE` for the probe)

Evidence:

- `docs/evidence/IEMS-ARCH-D60b/verify.md`
