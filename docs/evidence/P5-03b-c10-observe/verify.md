# P5-03b c10-observe verify: observe-only strategy beat in iems_app

Unit goal. Compose the c10 strategy host into `iems_app` as an observe-only
runtime: one 100 ms timer after `iems_node_start` reads the four c10a samples
through a DataHub read port, builds one tick, steps the host, counts failures
and signals one log beat per second. The module holds no DataHub write handle,
no execution port and calls no write, publish, node-write or dispatch API.
Where a mistake is still possible, the tests pin it: bare-hub write counters
and the 8005 sentinel for zero writes, the log beat, the `now` guard, the
online placeholders, and four mutations.

Ticket. `/home/edge/migration/p5-03b-c10-observe-2026-11-29.md`

Baseline `01a2c7b5` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c10-observe/wt`, branch `worktree-P5-03b-c10-observe`. Not
pushed, not merged. `/tmp/iems-integration/wt`, `/home/edge/EdgeC` and
`/home/edge/test-platform` untouched.

## Commits

- Red `c8833a54`: header contract, stub (`init`/`tick` BAD_INPUT, adapter -1),
  A1-A9 module and app tests, both CMake registrations, the getter as a NULL
  stub. Focused ctest rc 8: module group setup failed (stub init), app test
  2/4 (`/tmp/p5-03b-c10-observe-verify/red-ctest.log`).
- Green `91124ea4`: module implementation and app assembly/start/destroy
  wiring. Focused ctest rc 0, module 7/7, app 4/4.
- `66606292`: the 8005 before/after values in the A8 evidence print.
- Hardening `958e47c2`: module A9 init/tick guard test (the app cannot reach
  observe-init failure) and four samples seeded before app start so A8 proves
  the real read -> build -> host path. Added after green during self-review; it
  passed without an implementation change and is noted as a red-first
  sequencing deviation.
- The evidence commit is the tip; the handback carries the final SHA.

## Change files

```
cmd/iems/iems_app_observe.h        new  151 lines (data shape, contracts)
cmd/iems/iems_app_observe.c        new  122 lines (implementation)
cmd/iems/iems_app.c                +99    (assembly, start, destroy, timer, getter)
cmd/iems/iems_app.h                +10    (observe getter)
cmd/iems/CMakeLists.txt            +1     (iems_app_lib source)
tests/test_iems_app_observe.c      new  418 lines (A1-A7, A9 guards)
tests/test_iems_app_observe_app.c  new  334 lines (A8, A9 app)
tests/CMakeLists.txt               +8     (two test registrations)
```

`git diff --stat 01a2c7b5..958e47c2`: 8 files changed, 1143 insertions(+).

Zero-write boundary check: `grep -nE
"datahub_(write|publish)|iems_node_(write_tag|dispatch_power)|iems_control_submit|exec"
cmd/iems/iems_app_observe.c` exits 1 (no match); the only DataHub call is
`datahub_read_shadow` at `iems_app_observe.c:104`.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule 1 shape and signatures | `iems_app_observe.h` reproduces the ticket structs and enum exactly |
| Rule 2 default cfg | `iems_observe_sample_cfg_default`: 1003/8001 scale 0.001, 4003/4001 scale 1.0, all non-inverting, max_age 3000 |
| Rule 3 init | NULL ctx/host/read/samples, max_age 0, any zero tag -> BAD_INPUT before any write; success copies samples/port, zeroes last_* and counters |
| Rule 4 tick | BAD_INPUT (ctx/out NULL, now 0, now <= last) leaves out and counters untouched; sample invalid and host reject paths count, compute log_now, update last_tick; success sets host_rc 0, sample_status OK |
| Rule 4 online flags | `iems_samples_build(..., true, true, true, 0.0, ...)` with the placeholder comment |
| Rule 5 read adapter | `iems_observe_read_shadow`: ns -> ms, missing slot (rc or ts 0) -> -1 with only `out->rc` written |
| Rule 6 assembly | after `_load_startup_configs`, ems_present -> cfg_from_ems, create, init; any failure logs ERROR, `iems_app_destroy`, NULL; ABSENT logs INFO and leaves observe off |
| Rule 6 start | after `iems_node_start`, timer 100/100 guarded by `observe_host` |
| Rule 6 destroy | timer stop+close next to monitor/pressure/reconcile; host destroy before `iems_node_destroy` |
| Rule 6 getter | `iems_app_get_observe` returns the ctx only while the host lives |
| Rule 7 CMake | hand-written source list entry and two test targets |
| Rule 8 purity | no IO/clock/global/allocation in the module; the app owns the clock |

## Acceptance A1/A2/A3/A5 hand calculations

A1: grid 10000 W * 0.001 = 10 kW; pv 2000 W * 0.001 = 2 kW; batt -3.0 kW *
1.0 = -3 kW; soc 50 * 1.0 = 50; load = 10 + 2 + (-3) - 0 = 9 kW; minute 480 =
08:00; first tick -> log_now true, logs 1.

A2: t=1000 first log; t=1500 is 500 ms after it -> no log; t=2000 is 1000 ms
after the last log -> log; t=2500 is 500 ms after -> no log; logs 2, ticks 4.

A3: the 4003 read returns -1, so the four reads fail; no build and no host
step; ticks 1, sample_invalid 1; tick and output stay zero. Recovery at
t=1100 with ts=1000: ticks 2, sample_ok 1, sample_invalid 1, log_now false
(100 ms after the log at 1000).

A5: a direct host step at 5000 makes the observe tick at 1000 non-monotonic
for the host: sample_ok 1, host_rejected 1, output zero, host_rc -1; t=6000 is
accepted again. The repeated t=6000 is the observe BAD_INPUT guard: no
counter change and out untouched.

## Acceptance commands and raw output

All commands run in `/tmp/iems-p5-03b-c10-observe/wt`.

### Configure

```
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
-- Configuring done (2.1s)
-- Generating done (1.0s)
-- Build files have been written to: /tmp/iems-p5-03b-c10-observe/wt/build
rc=0
```

### Red (stub, commit c8833a54)

```
$ cmake --build build --target test_iems_app_observe test_iems_app_observe_app -j"$(nproc)"   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_app_observe' --output-on-failure
1/2 Test #177: test_iems_app_observe ............***Failed    0.00 sec
[==========] tests: Running 7 test(s).
[==========] tests: 0 test(s) run.
[  PASSED  ] 0 test(s).
2/2 Test #178: test_iems_app_observe_app ........***Failed    0.11 sec
[==========] tests: 4 test(s) run.
[  PASSED  ] 2 test(s).
0% tests passed, 2 tests failed out of 2
ctest rc=8
```

The app run in red leaked the first app (A8 failed on the NULL getter before
destroy), which held the REST port and made the later ABSENT test fail too;
both are red-shape failures, not product behavior.

### Green (commits 91124ea4 + 958e47c2)

```
$ cmake --build build --target test_iems_app_observe test_iems_app_observe_app -j"$(nproc)"   # rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_app_observe' --output-on-failure
1/2 Test #177: test_iems_app_observe ............   Passed    0.00 sec
2/2 Test #178: test_iems_app_observe_app ........   Passed    0.35 sec
100% tests passed, 0 tests failed out of 2
ctest rc=0
```

Module binary (`/tmp/p5-03b-c10-observe-verify/final-module-raw.log`):

```
A1 tick grid=10.000 pv=2.000 load=9.000 soc=50.000 online=1/1/1 out_ts=1000
A2 t=1000 log_now=1 logs=1
A2 t=1500 log_now=0 logs=1
A2 t=2000 log_now=1 logs=2
A2 t=2500 log_now=0 logs=2
A3 invalid: ticks=1 invalid=1 logs=1
A5 rejected: host_rc=-1 ticks=1 host_rejected=1
A6 tag=1003 type=1 quality=0 ts_ms=1750535 value=12345.000
A6 missing tag rc=-1 (fields untouched)
A7 shadow writes delta=0 reads delta=40 ticks=10; 8005 bytes equal
[  PASSED  ] 8 test(s).
```

App binary (`/tmp/p5-03b-c10-observe-verify/final-app-raw.log`):

```
[INFO][CORE] [IEMS-OBSERVE] ticks=1 sample_ok=1 sample_invalid=0 host_rejected=0 logs=1
             grid=10.000 pv=2.000 batt=-3.000 soc=50.000 pcs_p=0.000 group_result=0
A8 ticks=2 sample_ok=2 sample_invalid=0 host_rejected=0 logs=1;
   8005 before=321.500 after=321.500 bytes_equal=1
A8 residual handles after destroy=7 (pre-existing app/subsystem), active 100ms timers=0
A9 bad ems: assemble NULL
A9 host create failure: assemble NULL, singleton released
A9 ems absent: boot OK, observe getter NULL
[  PASSED  ] 4 test(s).
```

The `[IEMS-OBSERVE]` line came from the real 100 ms app timer during the
250 ms run: the seeded samples reached the host, grid/pv/batt/soc and
`group_result` came from the tick and host output, and the second beat at
t+100 ms did not log. The line is 179 bytes including the timestamp prefix
(< 512).

### 8005 sentinel

A8 publishes scalar 8005 = 321.5 before `iems_app_start`, reads the 64-byte
shadow value into `before`, runs the started app for 250 ms (two observe
beats) and reads it again: `bytes_equal=1` (`memcmp` over the full
`pipe_msg_t`) and both values 321.5. A7 measures the bare-hub counters:
`total_shadow_writes` delta 0, `total_shadow_reads` delta 40 over 40 adapter
reads, then 10 observe ticks add no writes and leave the 8005 bytes equal.

## Mutation table (A10)

Each mutation was applied to `cmd/iems/iems_app_observe.c` after green,
rebuilt and run through `ctest -R '^test_iems_app_observe$'`; the file was then
restored with `git checkout` and the same test re-run green. Logs are
`/tmp/p5-03b-c10-observe-verify/mutation-<x>.log` and
`mutation-<x>-restore.log`.

| Mutation | Change | ctest rc | Red test (first assertion) | Restore |
| --- | --- | --- | --- | --- |
| a | sample-invalid branch steps the host with a valid tick | 8 | A3 (`tick_is_zero` at line 197) | rc 0 |
| b | `note_log` always true (log every tick) | 8 | A2 (`1 != 0` line 177), A3 (`log_now is not false` line 214) | rc 0 |
| c | online flags `false, false, false` | 8 | A1 (`grid_online is not true` line 150) | rc 0 |
| d | drop `now_ms <= ctx->last_tick_ms` | 8 | A5 (`3 != 1` line 276: repeated now returns HOST_REJECTED instead of BAD_INPUT) | rc 0 |

Mutation d assumes A5 covers the observe `now` guard; as written in the ticket
A5 only covers the host's guard, so the repeated-now assertion was added to
A5 (`test_iems_app_observe.c:271-277`) to make the mutation observable.

## Guards (A11)

```
$ python3 ci/scripts/check_no_dynamic_memory.py --root .    rc=0  No new violations
$ python3 ci/scripts/check_stack_usage.py --root .          rc=0  No new violations
$ python3 ci/scripts/check_alloc_null.py --root .           rc=0  No violations
$ python3 ci/scripts/check_component_boundary.py --root .   rc=0  clean
$ python3 ci/scripts/check_plane_isolation.py --root .      rc=0  No new violations
$ python3 ci/scripts/check_open_closed_plugins.py --root .  rc=0  No new violations
```

Logs are `/tmp/p5-03b-c10-observe-verify/guard-*.log`. Focused ctest is green
(module 8/8, app 4/4). Full ctest, arch gates, fanalyzer and ASAN were not
run, per the ticket; the main thread runs the full battery after merge.

## Hardening pass: mutation gaps (A10b)

The c10-observe interrogator (2026-11-29) verified eight mutations that kept
the committed A1-A9 suite green. Each gap now has a test. The
battery is `/tmp/p5-03b-c10-observe-verify/hardening/run_mutations.sh` with
logs in `.../mutations/`; each row below was run three times: hardened suite
(expect red), committed tests on the same mutation (expect green), restored
(expect green).

New module tests (`tests/test_iems_app_observe.c`):

- `test_invalid_beat_does_not_step_host`: after a read failure at now 1000 and
  a build failure at now 5000, a direct `iems_strategy_host_step` at each now
  succeeds (0); it returns -1 if the invalid beat consumed the host slot.
- `test_first_log_below_1000`: a first tick at now 500 sets log_now and logs 1.
- `test_adapter_quality/type/tag`: the GRID shadow slot holds quality 1, type
  EVENT or tag 9999; the adapter returns those exact fields and the full tick
  is SAMPLE_INVALID with sample_ok 0 and the host not stepped.

New A8 assertions (`tests/test_iems_app_observe_app.c`): stdout and stderr are
dup2'd to a file for the run, the loop runs until `ticks >= 2` (bounded at
1 s), and the capture must hold exactly one `[IEMS-OBSERVE]` line whose
`grid=10.000 pv=2.000 batt=-3.000 soc=50.000` matches the A1 values.

| Mutation | Hardened suite | New red test (first assertion) | Committed suite |
| --- | --- | --- | --- |
| read-failure branch steps host at now | rc 8 | `test_invalid_beat_does_not_step_host` (-1 != 0) | 2/2 green |
| build-failure branch steps host at now | rc 8 | `test_invalid_beat_does_not_step_host`, `test_adapter_quality/type/tag` (-1 != 0) | 2/2 green |
| delete `if (!result.log_now) return;` | rc 8 | A8 (2 != 1 log lines) | 2/2 green |
| log batt field adds grid and pv | rc 8 | A8 (21.000 != -3.000) | 2/2 green |
| adapter `quality = 0` | rc 8 | `test_adapter_quality` (0 != 1) | 2/2 green |
| adapter `type = SCALAR` | rc 8 | `test_adapter_type` (1 != 4) | 2/2 green |
| adapter `tag_id = tag_id` (requested) | rc 8 | `test_adapter_tag` (1003 != 9999) | 2/2 green |
| delete first-log `logs == 0` term | rc 8 | `test_first_log_below_1000` (log_now false) | 2/2 green |

The A8 window is `ticks >= 2` rather than a fixed 250 ms: a stalled runner can
deliver one beat in 250 ms, which would hide the deleted log gate. Two beats
make the single-line assertion decisive.

An A8 assertion failure longjmps before `iems_app_destroy`, so a red app run
leaves that app live for the rest of the binary (A9 cascade) and leaks its
DataHub segment; the battery removes unmapped segments between runs. This is a
red-path artifact only; the green path destroys the app.

## Residuals and deviations

1. A1 prose vs formula. The ticket says "batt=-3000 kW" but also expects
   `p_load_kw=9.0` with 4003 scale 1.0 (ticket lines 59 and 116). Those cannot
   both hold: load = 10 + 2 + (-3000) = -2988. The explicit `p_load_kw=9.0`
   and the scale table win, so the fake sample is -3.0 kW. The test comment
   records the conflict.

2. Log field `batt`. The ticket's log field list (line 92) asks for `batt`,
   but `iems_strategy_host_tick_t` carries load, not battery power. With
   `p_ev_kw = 0` the battery power is exactly `p_load - p_grid - p_pv`, so the
   app derives it from this tick's fields (`iems_app.c`, `_on_observe_timer`).
   No stale value is kept; a failed sample logs zeros.

3. A8 `uv_walk` zero handles is infeasible on this tree. After
   `iems_app_destroy` the loop kept 7 handles, all pre-existing and none from
   observe: 1 TCP + 1 active timer (the REST server and its timeout timer) and
   5 inactive bus/engine timers. Evidence: `iems_app.c:632` calls
   `rest_server_create_in_ex(NULL, ...)` and discards the pointer, and no
   product code calls `rest_server_destroy`
   (`adapters/rest_api/src/rest_server.c:1471`); `bus_orchestrator.c:67`
   creates `audit_timer` and `bus_orchestrator_destroy`
   (`bus_orchestrator.c:167-174`) never closes it; `master_engine.c:330` and
   `slave_engine.c:184` create engine timers closed only by their own close
   callbacks, not by app destroy. `tests/test_iems_pcs_settings.c:409-411`
   already documents that app destroy may leave initialized handles and closes
   them in the test. A8 therefore asserts the observe-specific contract: no
   active 100 ms timer remains after destroy (a leaked observe timer would be
   one), then drains and closes the pre-existing handles with the same helper
   so `uv_loop_close` succeeds. Fixing the pre-existing leaks would touch
   other slices' modules and is left as a residual.

4. Read adapter and never-written slots. Rule 5 only describes a nonzero
   `datahub_read_shadow` return as failure, but a never-written slot returns 0
   with `ts == 0` (`modules/edge_core/src/datahub.c:264-289`). A6 requires a
   missing tag to return nonzero, so the adapter maps `ts == 0` to -1 and
   writes only `out->rc`. The header documents this.

5. A9 observe-init failure is unreachable through the app: the default cfg is
   always valid and `iems_strategy_host_cfg_from_ems` only yields values the
   host accepts. The app-level A9 test therefore fails host create with an
   occupied singleton, and the observe-init half is covered at module level by
   `test_a9_init_and_tick_guards` (BAD_INPUT for every bad input, ctx and out
   untouched).

6. GRID_POWER/BATTERY_POWER unit and sign are still unverified on site
   (ticket residual). The cfg uses W/kW scaling and no inversion; a
   confirmation needs field data.

7. The app's real sample reads in A8 come from four samples seeded into the
   hub because the golden buses are not connected in the test. The beat path
   (timer -> read port -> build -> host -> counters/log) is exercised; a
   polled-device end to end run is out of scope.

8. The A9 module guard test and the A8 seeded samples were added after the
   green commit during self-review, not in the red commit. They pass without
   implementation changes; the red-first sequence covers A1-A8.

## Residual: c10 app lifecycle (moved to c13)

The app-lifecycle adversary review (2026-11-29) found three defects in the same
lifecycle class, none in the observe beat:

- a second `iems_app_assemble` in one process returns NULL at the host
  singleton but still runs `iems_app_destroy`, which unlinks the live app's
  DataHub shadow, clears wasm globals and leaves edge_api/orchestrator globals
  pointing at freed storage; the live app then wedges;
- a second `iems_app_start` re-runs `uv_timer_init` and segfaults, and
  `iems_node_start`'s -1 is ignored;
- `iems_app_destroy` leaves the pre-existing REST/bus/engine handles open
  (Residual 3), and destroy A then assemble B on the same loop crashes in
  `uv__finish_close`.

A8 pins only the observe-specific contract (no active 100 ms timer after
destroy). The three findings are out of this slice and are tracked, with the
reproduction matrix, in
`/home/edge/migration/p5-03b-c13-app-teardown-leaks-2026-11-29.md`.
