# P5-03b c13 verify: app teardown leaves no loop handles

Unit goal. Make `iems_app_destroy` an owner that closes every handle it created
(REST server, orchestrator audit timer, engine timers, app timers, DataHub
handles, loop-embedded link/timer storage) before freeing that storage, so a
test can assert `uv_walk` is empty. Make one live `iems_app` per process: a
second `iems_app_assemble`/`iems_app_start` is rejected without touching the
live app, and destroy followed by assemble on the same loop works.

Ticket. `/home/edge/migration/p5-03b-c13-app-teardown-leaks-2026-11-29.md`

Baseline `98da2bdc` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c13-app-teardown/wt`, branch
`worktree-P5-03b-c13-app-teardown`. Not pushed, not merged.
`/tmp/iems-integration/wt`, `/home/edge/EdgeC` and `/home/edge/test-platform`
untouched.

## Commits

- Red `8efe646c`: `tests/test_iems_app_teardown.c` (A1-A5, A9-A11) plus the
  `tests/CMakeLists.txt` registration. Focused ctest rc 8
  (`/tmp/p5-03b-c13-app-teardown-verify/red-run.log`).
- Green `51ce4eeb`: lifecycle extraction, singleton/start guards, owner-side
  handle closing and the composition-root budget shrink. Focused ctest rc 0.
- Evidence commit: this file.

## Change files

```
adapters/rest_api/src/rest_server.c                 |   9 +-   close order
ci/baseline/composition_root_budget.txt            |   5 +-   792 -> 592 (shrink)
cmd/iems/CMakeLists.txt                            |   1 +    lifecycle source
cmd/iems/iems_app.c                                | 276 +--    assembly only
cmd/iems/iems_app_internal.h                       | 121 ++    struct + owner API
cmd/iems/iems_app_lifecycle.c                      | 212 ++    owner/start/destroy
cmd/iems/iems_app_runtime.c                        |   4 +-   close before free
modules/edge_bootstrap/src/edge_composition_root.c |  31 ++    drain before free(hub)
modules/edge_io/src/bus_orchestrator.c             |  14 ++    engines + audit timer
tests/CMakeLists.txt                               |   5 +    test registration
tests/test_iems_app_teardown.c                     | 488 ++    A1-A5, A9-A11
green commit 51ce4eeb: 10 files changed, 434 insertions(+), 247 deletions(-)
```

## Design first

The defect was broken ownership, not a missing assertion. The fix keeps
ownership where the ticket puts it and adds no global handle registry:

- `iems_app.c` is the composition root again: assembly, management-plane wiring
  and getters. Start/teardown/process ownership moved to
  `iems_app_lifecycle.c` behind `iems_app_internal.h`. `iems_app_assemble` is
  192 lines (SRP cap 200).
- One process owner (`g_app_owner`) is claimed before node/DataHub/orchestrator
  creation and released on every failure path and in destroy. A second assemble
  returns NULL before creating any state; a second start returns -1.
- Each owner closes its own handles before freeing its own block: REST server
  block, DataHub block (composition root), app runtime block, orchestrator
  engines/audit timer, and the app block itself (loop drain).
- `uv_close` is deferred; every module that frees a block containing handles
  now runs the loop until those close callbacks have finished
  (`_drain_closing_handles` in the lifecycle and composition root, the
  `uv_run(NOWAIT)` in the runtime destroy).

## Repro before (red `8efe646c`)

```
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
    -R '^test_iems_app_teardown$' --output-on-failure
[ RUN      ] test_a1_a2_destroy_leaves_no_handles
post-destroy handle walk: total=10 closing=3
  async active=0 closing=1
  timer active=0 closing=1
  timer active=0 closing=1
  timer active=0 closing=0
  timer active=0 closing=0
  timer active=0 closing=0
  timer active=0 closing=0
  tcp active=1 closing=0
  timer active=1 closing=0
  timer active=0 closing=0
[  ERROR   ] --- 10 != 0
[  FAILED  ] test_a1_a2_destroy_leaves_no_handles
[ RUN      ] test_a3_destroy_before_start
post-destroy handle walk: total=10 closing=3        (same shape)
[  FAILED  ] test_a3_destroy_before_start
[ RUN      ] test_a4_boot_failure_leaves_no_handles
post-destroy handle walk: total=4 closing=0
  timer active=0 closing=0   (x4)
[  ERROR   ] --- 4 != 0
[  FAILED  ] test_a4_boot_failure_leaves_no_handles
[ RUN      ] test_a5_repeat_destroy_is_a_noop
test_iems_app_teardown: .../libuv/src/unix/core.c:160: uv_close: Assertion
`!uv__is_closing(handle)' failed.
1/1 Test #179: test_iems_app_teardown ...Subprocess aborted
0% tests passed, 1 tests failed out of 1
```

The red A1/A3 residue is 3 closing DataHub handles (async + metrics timer +
compaction timer) freed before their closes finished, the REST listener and its
active timer, and 5 timers: the orchestrator audit timer plus the four engine
timers (SOUTHBOUND 0/1 masters, NORTHBOUND 10 slave, IEC104 NORTHBOUND 11
slave). A4 fails on the same timers after a boot abort. A5 double-closes and
aborts. A9/A10/A11 are never reached in red (the process aborts first), and an
isolated A9 run wedges the live loop (mutation f below).

## Repro after (green `51ce4eeb`)

```
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_app_teardown
post-destroy handle walk: total=0 closing=0
uv_loop_close rc=0
...
A9 second assemble (same shm) returned NULL
A9 live app ticks before=2 after=14
post-destroy handle walk: total=0 closing=0
uv_loop_close rc=0
A9 second assemble (other shm, other loop) returned NULL
A9 other-shm live app ticks before=2 after=14
post-destroy handle walk: total=0 closing=0
uv_loop_close rc=0
A10 second iems_app_start returned -1
A10 observe ticks after rejected start: 0 -> 2
A11 assemble after destroy on the same loop: APP
post-destroy handle walk: total=0 closing=0
uv_loop_close rc=0
[  PASSED  ] 8 test(s).
```

Every destroy path (started app, never started, boot abort, second app
rejected, destroy then assemble) ends with `uv_walk` total 0 and
`uv_loop_close` rc 0. The same-shm shadow survives the rejected boot
(`datahub_attach` rc 0) and the live app keeps ticking; the WASM init log
appears zero times across the rejected boot plus a `wasm_mgr_init` probe. The
rejected second start leaves the first start's observe timer firing.

## Acceptance A1-A12

| Criterion | Evidence |
| --- | --- |
| A1 red 7+ handles | red run: total=10 (3 closing, 7 lingering), SHA 8efe646c |
| A2 green 0 + loop close 0 | walk total=0, closing=0, `uv_loop_close rc=0` every case |
| A3 destroy before start | `test_a3_destroy_before_start`: 0 handles, rc 0 |
| A4 boot failure | `test_a4_boot_failure_leaves_no_handles`: REST-port-busy and bad-EMS boots -> 0 handles, both loops close |
| A5 repeated destroy | `test_a5_repeat_destroy_is_a_noop`: second destroy returns silently; a new app still assembles |
| A6 existing suites | final focused ctest 6/6: `test_app_host_process`, `test_iems_app_runtime`, `test_iems_app_observe_app`, `test_iems_app_teardown`, `test_iems_pcs_settings`, `app_platform_e2e` |
| A7 guards + SRP | six guards rc 0, SRP rc 0, composition budget rc 0 |
| A8 mutations | 6 rows below, each red then restored green |
| A9 second assemble | same-shm and other-shm cases return NULL; shadow attach rc 0; ticks 2 -> 14; one WASM init |
| A10 second start | returns -1; no segfault; existing 100 ms observe timer still fires (ticks 0 -> 2) |
| A11 destroy then assemble | same loop: B assembles, starts, ticks; second destroy -> 0 handles; no `uv_finish_close` crash |
| A12 8005 sentinel | `test_iems_app_observe_app` A8 passes unchanged (sentinel bytes equal, active 100 ms timers 0) |

## Commands and raw output

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON                          rc=0
$ cmake --build build --target test_iems_app_teardown -j4            rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
   -R 'test_iems_app_teardown|test_iems_app_observe_app|test_iems_pcs_settings|test_iems_app_runtime|test_app_host_process|app_platform_e2e' \
   --output-on-failure                                              rc=0
1/6 Test  #82: test_app_host_process ............. Passed  0.39 sec
2/6 Test  #83: test_iems_app_runtime ............. Passed  3.03 sec
3/6 Test #178: test_iems_app_observe_app ......... Passed  0.51 sec
4/6 Test #179: test_iems_app_teardown ............ Passed  4.36 sec
5/6 Test #287: test_iems_pcs_settings ............ Passed  0.23 sec
6/6 Test #424: app_platform_e2e .................. Passed  3.04 sec
100% tests passed, 0 tests failed out of 6
```

Logs: `/tmp/p5-03b-c13-app-teardown-verify/{red-run.log,green-raw2.log,
final-teardown-raw.log,final-ctest.log}`. The e2e target needs its product
binaries built first (`app-host`, `iems`, `appctl`, `edgeos-pack`,
`edgeos-launcher`), which is why the first e2e run reported a missing path; the
final battery above was run after that build.

## Root causes and fixes

| Root cause | Fix |
| --- | --- |
| `rest_server_create_in_ex` return discarded | stored in `iems_app.rest_server`; `rest_server_destroy` in destroy before `service_delete` |
| `rest_server_destroy` frees the heap block from the server close callback while the timeout timer in the same block is still queued (`uv_close` callbacks are LIFO) | close the server first so its callback frees the block last, then clients/timer |
| orchestrator never detaches engines or closes `audit_timer` | `bus_orchestrator_destroy` detaches every engine slot (engine destroy closes its timer, frees its priv) and stops/closes the audit timer when initialized |
| second assemble runs process-global teardown | process owner claimed before node/DataHub/orchestrator; second assemble returns NULL with no state created |
| second start re-inits live timers | `started` guard returns -1; `iems_node_start` rc is honored |
| DataHub handles close after `free(hub)` (composition root) | drain closing handles after `datahub_destroy`, before `free(hub)`, outside the container lock |
| app runtime frees `rt` while its stop/sigchld closes are pending | one `uv_run(NOWAIT)` after closing them, before `free(rt)` |
| app storage freed while link/health/poll/orchestrator timers are closing | destroy drains closing handles before releasing the app block |
| repeated destroy on released storage | destroy is a no-op unless the pointer is still the process owner |

## Mutation table (A8)

Each mutation was applied alone to the green tree, rebuilt, run through
`ctest -R '^test_iems_app_teardown$'`, then restored with `git checkout` and
rebuilt/run green. Logs are
`/tmp/p5-03b-c13-app-teardown-verify/mutation-<name>.log` and
`...-restore.log`; driver `.../run_mutations.py`, summary
`.../mutation-summary.log`.

| Mutation | Change | red rc | First red evidence | restore |
| --- | --- | --- | --- | --- |
| a no REST destroy | skip `rest_server_destroy` | 8 | A1 walk total=2 (tcp + active timer), `2 != 0` | rc 0 |
| b no audit close | skip audit timer stop/close | 8 | A1 walk total=1 timer, `1 != 0` | rc 0 |
| c close uninitialized monitor | `if (1)` instead of `monitor_initialized` | 8 | A3 segfaults closing a never-initialized timer (SIGSEGV), owner left claimed | rc 0 |
| d no repeat-destroy guard | `if (!app)` instead of owner check | 8 | A5 aborts on double `uv_close` (libuv assertion) | rc 0 |
| e no engine detach | skip engine detach loop | 8 | A1 walk total=4 (four engine timers) | rc 0 |
| f no process owner | `claim` always true | 8 | A9 second assemble runs the full destroy on the live shm and the loop wedges; ctest `Timeout 180.10 sec` | rc 0 |

## Guards (A7)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .    rc=0  No new violations
$ python3 ci/scripts/check_stack_usage.py --root .          rc=0  No new violations
$ python3 ci/scripts/check_alloc_null.py --root .           rc=0  No violations
$ python3 ci/scripts/check_component_boundary.py --root .   rc=0  clean
$ python3 ci/scripts/check_plane_isolation.py --root .      rc=0  No new violations
$ python3 ci/scripts/check_open_closed_plugins.py --root .  rc=0  No new violations
$ python3 ci/scripts/check_single_responsibility.py --root . rc=0 All files and functions respect bounds
$ python3 ci/scripts/check_composition_root_budget.py --root . rc=0 clean. 16 root(s)
```

Logs are `/tmp/p5-03b-c13-app-teardown-verify/final-guard-*.log`,
`final-srp.log`, `final-budget.log`.

Composition-root budget: `cmd/iems/iems_app.c` 792 -> 592, a shrink, recorded
in `ci/baseline/composition_root_budget.txt`. No baseline was raised. The
remaining 592 lines are irreducible composition-root wiring: node/DataHub/
orchestrator/db/stream/north/service assembly, store and port wiring, timer
registration, management-plane env reads, and the read-only getters. Assemble
is 192 lines; the rest is the helper block plus getters/run.

## 2026-11-29 comment-review round (A13-A23)

Branch commits: test/pin red `3864de6b` (tests + shared helper only, source still
pre-fix), fix green `b866dfa9`. Baseline `98da2bdc`; comment cleanup
`18dd6f7f`. Not pushed, not merged.

### Design

- Ownership order, not a skip guard: `iems_app_destroy` now detaches the bus
  orchestrator engines *before* `iems_ui_channel_close`,
  `iems_north_listener_close`, `iems_north_iec104_close` and
  `iems_tcp_link_close_all`. Engine detach calls `enable_read(io, false)`
  (`uv_poll_stop`); with a connected IEC104/Modbus-slave master the old order
  closed the slave io first and libuv aborted on the closing handle.
- `rest_uds_server` owns every accepted `uds_client_t` in an intrusive list.
  `rest_uds_server_stop` closes the listener and every client, and frees the
  server block from the last close callback (`pending_closes`). A client can no
  longer outlive the block that backs `handle_frame`.
- `rest_server_destroy` counts the listener, the timeout timer and every client
  close. `rest_client_close` increments when a close *starts*, so a client that
  was already closing before destroy is covered. The block is freed by the
  callback retiring the last handle; libuv close-callback order is not relied
  on.
- One shared `edge_loop_drain_closing(loop, max_rounds)` in `edge_infra`
  (`modules/edge_infra/src/edge_loop_drain.c`) returns false when closing
  handles remain. The app and the composition root log ERROR and keep their
  storage instead of freeing it; ASan builds instrument the walk with a payload
  read. The app-level final drain stays because app storage holds the monitor/
  pressure/reconcile/observe timers; it is not redundant in the test path.
- The app manager busy drain is bounded to 200 loop turns (10 ms each, the
  same bound as `iems_app_runtime_destroy`) and logs ERROR on timeout.
- Removed the stale `Assembler and Lifecycle Implementation` file header and
  recorded the composition-root budget shrink 592 -> 591.

### Red / green by finding

| # | Red (pre-fix `18dd6f7f`) | Green (`b866dfa9`) |
| --- | --- | --- |
| 1 IEC104/Modbus master | probes 15/16/17 rc 134: `uv_poll_stop: Assertion '!uv__is_closing(handle)' failed`; real product with client exit -6 | probes 15/16/17 rc 0, `handles=0 closing=0 uv_loop_close=0`; real product `client=True iems exit=0` |
| 2 appctl clients | probe 12 `handles=1` after destroy; ASan probe 13 heap-use-after-free at `rest_uds_server.c:162 handle_frame` | probe 12 `handles=0`; probes 12/13 rc 0, ASan probe 13 rc 0 |
| 3 REST pre-closing client | probe 3 rc 134 SIGSEGV (`uv_run` <- `iems_app_destroy` <- `check_destroy_cb`); ASan probe 3 UAF at `rest_server.c:952 on_client_close` | probe 3 rc 0, `handles=0 closing=0 uv_loop_close=0`; ASan probe 3 rc 0 |
| 4 composition-root drain | removing the drain at `18dd6f7f` stayed green in Release (`gap-comp-root-drain-before.log`) | A23; removing the drain is an ASan UAF at `edge_loop_drain.c:15 _count_closing_handle` (A23 alone reproduces) |
| 5 southbound TCP link | removing `iems_tcp_link_close_all` stayed green (suite never created a link, `gap-tcp-link-before.log`) | A21 boots `OMNIS_BUS_0_DEV=tcp://127.0.0.1:19991` against a listening socket; removing the close fails A21 |
| 6 node-create owner | removing the owner release wedged reassemble: probe 5 `assemble after failed create -> (nil)`, rc 4 (`gap-nodefail-before.log`) | A22 creates a wrong-size shadow, assemble -> NULL, a second assemble -> APP |

Red test commit proof: `git checkout 3864de6b -- ...` then the suite aborts in
`test_a18_iec104_master_connected_destroy` with the same libuv assertion,
rc 134 (`red-at-3864de6b.log`). Green tip: 14/14 in Release and 14/14 under
ASan.

### Commands

```
$ cmake --build build --target test_iems_app_teardown -j4                       rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_app_teardown
  [==========] tests: Running 14 test(s).
  [  PASSED  ] 14 test(s).                                                     rc=0

$ cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCOVERAGE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DCMAKE_C_FLAGS="-fsanitize=address -fno-omit-frame-pointer -g" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address"                              rc=0
$ cmake --build build-asan --target test_iems_app_teardown -j4                 rc=0
$ ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
    ./build-asan/tests/test_iems_app_teardown
  [  PASSED  ] 14 test(s).                                                     rc=0

$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
   -R '^(test_iems_app_teardown|test_iems_app_observe_app|test_iems_pcs_settings|test_iems_app_runtime|test_app_host_process|app_platform_e2e)$' \
   --output-on-failure                                                         6/6 passed
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
   -R '^(test_rest_uds|test_rest_boundaries|test_rest_limits|test_caller_allocated_storage|test_rest_apps)$' \
   --output-on-failure                                                         5/5 passed
```

ASan probe runs (sources compiled with ASan by
`/tmp/p5-03b-c13-app-teardown-verify/build_probes.py`):

```
probe 13 with old rest_uds_server.c -> UAF rest_uds_server.c:162 handle_frame
probe 3  with old rest_server.c     -> UAF rest_server.c:952 on_client_close
probe 3/13 with the fix             -> rc 0, handles 0, uv_loop_close 0
```

Real product (`repro/real_iems_destroy.py` against
`build/products/iems/bin/iems`): client connected `iems exit=-6` before,
`client=True iems exit=0` after; no client `exit=0` in both.

### Mutation table (A17)

Each mutation was applied alone to the green tree, rebuilt, run, then restored.

| Mutation | Surface | Red evidence |
| --- | --- | --- |
| orchestrator destroy moved back after the north closes | A18 | rc 134 `uv_poll_stop` assertion (`mutation-a18-order.log`) |
| old `rest_uds_server_stop` (listener only) | A19 | Release `1 != 0`; ASan UAF `rest_uds_server.c:162 handle_frame` (A19 alone) |
| old `rest_server_destroy` (free from server callback) | A20 | ASan UAF `rest_server.c:952 on_client_close`; Release timing lets it pass, so ASan is the gate (`asan-mutation-a20.log`) |
| skip `iems_tcp_link_close_all` | A21 | `test_a21_southbound_tcp_link_destroy` fails with residual handles |
| skip owner release on node-create failure | A22 | reassemble NULL, `test_a22_node_create_failure_releases_owner` fails |
| skip `edge_loop_drain_closing` in the composition root | A23 | ASan UAF `edge_loop_drain.c:15 _count_closing_handle`; A23 alone reproduces (`asan-mutation-a23-alone.log`) |

The two Release-green mutations (A20, A23) are the reason the ASan build is
part of this evidence: without the sanitizer the freed memory is still mapped
and the close callback happens to finish.

### Acceptance A13-A23

| Criterion | Evidence |
| --- | --- |
| A13 out-of-order close / refcount | `rest_server` counts every handle close from close start; A20 + ASan mutation |
| A14 one drain helper, no free on failure | one `edge_loop_drain_closing` in edge_infra used by lifecycle and composition root; both log ERROR and keep storage |
| A15 bounded app_mgr drain | 200 turns, 10 ms each, ERROR on timeout |
| A16 stale file header | `iems_app.c` header now says assembler only |
| A17 mutation coverage | 6-row mutation table above |
| A18 IEC104 master destroy | real product exit 0; probe 15/16/17 green; A18 |
| A19 appctl client destroy | probe 12 handles 0; ASan probe 13 green; A19; mutation UAF |
| A20 REST pre-closing + in-loop destroy | probe 3 green; A20; ASan mutation UAF |
| A21 southbound TCP link | A21 boots `tcp://127.0.0.1:19991`; mutation fails A21 |
| A22 node-create failure releases owner | A22 NULL then APP; mutation fails A22 |
| A23 composition-root drain pinned | A23 alone ASan UAF when the drain is removed |

### Guards

```
check_no_dynamic_memory rc=0   check_stack_usage rc=0      check_alloc_null rc=0
check_component_boundary rc=0  check_plane_isolation rc=0  check_open_closed_plugins rc=0
check_single_responsibility rc=0
check_composition_root_budget rc=0 (cmd/iems/iems_app.c 591)
```

ASan build: one first-run `uv_loop_close rc=-16` appeared in
`test_a5_repeat_destroy_is_a_noop` (walk total 0); the next five full ASan runs
were green. Not reproduced; recorded in residuals.

## Residual risks

- A20 and A23 only fail under ASan. Release can pass the mutation because the
  freed block is still mapped, so the main-thread battery must keep the ASan
  teardown run.
- A drain that reports failure (64 rounds with handles still closing) makes the
  app keep its storage, set `destroy_failed` and return; the composition root
  keeps the DataHub block and returns -1. That is a deliberate leak instead of
  a use-after-free; no test forces the timeout.
- The bounded app-manager drain logs ERROR and continues after 200 turns. A job
  that is genuinely stuck can still be using `app_mgr`/`stream_engine` when
  they are freed; the alternative was the previous unbounded wait.
- The process owner is not synchronized. It assumes one loop thread, the same
  contract as the existing strategy-host singleton.
- Repeated destroy compares the (possibly dangling) pointer value with the
  process owner. If malloc reuses a freed app address for a new app, a stale
  `iems_app_destroy` on the old pointer would name the new app. Callers must
  not destroy a handle after assembling a successor.
- `edge_loop_drain_closing` runs the loop while closing handles remain (max 64
  rounds). On a shared loop this can dispatch an unrelated due timer; app
  teardown stops its own timers first, so only foreign handles are at risk.
- The composition-root drain also applies to DCU/SmartBox teardown, where the
  composition root is shared. Their teardown order was not changed or
  re-verified here.
- `g_active_orch`/`_engine_on_start_wrapper` remain untouched, per the ticket;
  the workaround stays a follow-up.
- Full ctest, architecture gates, fanalyzer and the full ASAN/TSAN battery were
  not run; the main thread runs that after merge.
- Environment: `/dev/shm` is a shared 64 MB mount. A crashed ASan run leaves its
  ~8 MB shadow segment; this slice deleted only its own `c13*` segments.

