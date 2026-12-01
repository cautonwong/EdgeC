# P5-03b c7b verify: EV overload-start semantics and disable reset

Goal. Make the EV strategy adapter honest about what it consumes. Rename
`u.ev.target_kw` to `overload_start_kw` and pin it to v3
`pcu_start_threshold` (the active stage's `expansion_start`), not
`pcu_target_power`; the `> 0` override rule stays the same. On a disabled or
manual tick, zero `ctx->phase` and return IDLE with no bit, so a stale ACTIVE
phase or `prev_target` cannot cross a session. BAD_CONFIG still preserves the
state.

Worktree `/tmp/iems-p5-03b-c7b-ev-sem/wt`, branch
`worktree-P5-03b-c7b-ev-sem`, base `c82cd889` (integration tip with the
union-to-struct cfg and the five-slot port). Not pushed, not merged, no other
worktree touched.

The pre-existing tracked `verify.md` is the P5-03c PF-state evidence carried
in by the base merge. This slice's evidence lives here and does not modify it.
The older `verify-p5-03b-c7-ev.md` keeps its historical `u.ev.target_kw`
wording.

## Commits

- red A1/A2: `53f45f31` tests only; A1 and A2 fail against the old
  no-reset adapter.
- red A3/rename: `69bc1c5b` tests only; the target does not compile because
  `overload_start_kw` does not exist yet.
- green: `d8f1a20f` port field rename, adapter reset, header contract, and
  the one-line migration of `tests/test_iems_coordinator_strategies.c:745`.

## Ticket-to-test mapping

| Ticket | Test |
| --- | --- |
| A1 disable reset | `test_a1_disabled` (ctx switch, ev switch, auto off, two ticks) |
| A2 ACTIVE to disable to enable | `test_a2_disable_reenable` |
| A3 overload start 50 vs 180 | `test_a3_overload_start_mapping` |
| A4 manual reset, NULL BAD_CONFIG no reset | A1 auto-off block plus `test_a7_bad_config` |
| A5 metadata unchanged | `test_metadata` |
| A6 only the EV bit | `test_a6_only_ev_bit` |
| A5b 0/negative/NaN retention | `test_a5b_overload_start_retention` |
| A7 mutations | mutation table below |
| A8 guards | guard table below |

Tests A4 to A11 in the file keep the earlier c7 ticket labels (overload,
mapping, retention, bit walk, bad config, property, group). The old
`test_a2_no_vehicle` and `test_a3_trigger` are now
`test_no_vehicle_min_limit` and `test_trigger_entry` so the c7b A2/A3 labels
are unambiguous.

## Commands and raw output

Configure, build, focused test (ticket list, no full ctest):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0, log /tmp/p5-03b-c7b-verify/configure.log
cmake --build build --target test_iems_ev_strategy -j"$(nproc)"
# rc=0, log /tmp/p5-03b-c7b-verify/build-final.log
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_ev_strategy' --output-on-failure
```

Green ctest output (`/tmp/p5-03b-c7b-verify/ctest-final.log`):

```
    Start 169: test_iems_ev_strategy
1/1 Test #169: test_iems_ev_strategy ............   Passed    0.00 sec

100% tests passed, 0 tests failed out of 1
```

The binary runs 13 cmocka tests, all passed
(`/tmp/p5-03b-c7b-verify/green.log`). The 10000-tick property line:

```
property: 10000 ticks, ok=1807 idle=8109 bad_config=84 enabled=1891 disabled=8109 overrides=12020 entries=72 exits=72, 0 violations
```

Red A1/A2 before the reset (`/tmp/p5-03b-c7b-verify/red-a1-a2.log`):

```
A1-ctx-disabled ... -> rc=1 phase=1->1 mask=0x0 ev=0.000 reason=ev:idle ts=1000
[  ERROR   ] --- Memory is not equal:
[   LINE   ] --- .../tests/test_iems_ev_strategy.c:180: error: Failure!
[  FAILED  ] test_a1_disabled
A2-manual ... -> rc=1 phase=1->1 mask=0x0 ev=0.000 reason=ev:idle ts=2000
[  FAILED  ] test_a2_disable_reenable
tests: 12 test(s) run. PASSED 10. FAILED 2.
```

Red A3/rename before the field existed
(`/tmp/p5-03b-c7b-verify/red-a3-compile.log`):

```
tests/test_iems_ev_strategy.c:119:20: error: 'struct <anonymous>' has no member named 'overload_start_kw'
```

A3's red at development time is the missing field name, because the old code
already put the old field into `expansion_start`. Its behavioral guard is
mutation c: with the override deleted, `A3-start-50` returns 499 instead of
449. A1/A2 are behavioral reds at the byte-zero assertion.

The affected coordinator test, migrated by the same rename, builds and runs
30/30 (`/tmp/p5-03b-c7b-verify/coordinator-build.log`,
`coordinator-test.log`).

## Hand calculations

A2 (threshold 1000, grid 800, ratio 1, trigger delay 2000, cp present >= 1.0,
active down delay 60000, min limit 16):

- t=1000, ACTIVE with `prev_target_kw` 200: cp 1.5 means
  `p_diff = 500 - 1.5 = 498.5 > reduce 10`, so the tick enters the down arm;
  the 60 s delay has not elapsed, target stays `prev_target` 200, phase
  ACTIVE.
- t=2000, `auto_mode=false`: reset, IDLE, no bit, ts 2000, `ctx->phase` zero.
- t=3000, enabled, cp 0 < 1.0: trigger IDLE, target `min_limit` 16, phase
  INACTIVE, active sub-state zero. The old `prev_target` 200 is not reused.
- t=4000, cp 1.5: trigger latch starts at 4000, elapsed 0 < 2000, WAITING,
  target 0.
- t=6000: elapsed 2000 >= 2000, entry target
  `floor((1000 - 800) * 1) = 200`, phase ACTIVE.

A3 (ACTIVE, cp 499, max_grid 100, apparent 1100 > threshold 1000, enter
delay 3000, ctx expansion 700):

- t=10000: overload latch starts, not active yet; target stays 499.
- t=13000: elapsed 3000 >= 3000, overload active. The active rule is
  `adjust = max(floor(max_grid - expansion_start), 0)`,
  `target = max(cp - adjust, min_limit)`.
- `overload_start_kw = 50` > 0 overrides expansion to 50:
  `adjust = floor(100 - 50) = 50`, target `499 - 50 = 449`.
- `overload_start_kw = 180` > 0 overrides expansion to 180:
  `adjust = max(floor(100 - 180), 0) = 0`, target 499.
- 0, -100 and NaN keep ctx expansion 700 because `x > 0` is false for all
  three: `adjust = max(floor(100 - 700), 0) = 0`, target 499. A5b pins this;
  NaN would give BAD_CONFIG if it were accepted as an override.

## Mutation table

Each mutation was applied to `cmd/iems/iems_ev_strategy.c` on the green tree,
built, run with the focused binary, then reverted with `git checkout` and
rebuilt green. Patches and logs are in `/tmp/p5-03b-c7b-verify/`. The binary
return code equals the number of failed tests.

| Mutation | Edit | Failing tests (binary rc) | Log |
| --- | --- | --- | --- |
| a | delete the `memset(&ctx->phase, ...)` in the disabled branch | A1, A2, A8 (rc=3) | `mutation-a-no-reset.log` |
| b | add the same memset after `out->setpoints.ts_ms = ...`, so every tick resets | A2, trigger_entry, A3, A4, A5, A5b, A6, A7, A8, A11 (rc=10) | `mutation-b-reset-every-tick.log` |
| c | delete the `overload_start_kw > 0` override block | A3, A5 (rc=2); A3-start-50 target 499 vs 449 | `mutation-c-ignore-override.log` |
| d | add the memset in the NULL/in/out/cfg BAD_CONFIG branch | A7 (rc=1, A7-null-cfg) | `mutation-d-bad-config-reset.log` |

Restored green after each mutation: build rc=0, focused binary rc=0
(`green-restored-<mutation>.log`). Mutation c is the A3 behavioral guard;
mutation d is the A4/BAD_CONFIG no-reset guard.

## Guards

Run from the worktree root. All rc=0.

| Guard | rc | Log |
| --- | --- | --- |
| `ci/scripts/check_no_dynamic_memory.py --root .` | 0 | `guard-no_dynamic_memory.log` |
| `ci/scripts/check_stack_usage.py --root .` | 0 | `guard-stack_usage.log` |
| `ci/scripts/check_alloc_null.py --root .` | 0 | `guard-alloc_null.log` |
| `ci/scripts/check_component_boundary.py --root .` | 0 | `guard-component_boundary.log` |
| `ci/scripts/check_plane_isolation.py --root .` | 0 | `guard-plane_isolation.log` |
| `ci/scripts/check_open_closed_plugins.py --root .` | 0 | `guard-open_closed_plugins.log` |

## Notes and residuals

1. The port field name now says what it maps: v3 `pcu_start_threshold` at
   `strategy_chargingpile.c:624`, used at `:710-713` as
   `expansion_start_power`. `pcu_target_power` only reaches v3's log, so the
   old name invited the wrong loader mapping.
2. The adapter header records the reset contract: v3 memsets the whole
   manager on every entry (`:836`, `:844-848`) so its phase never crosses a
   tick; EdgeC keeps cross-tick state and adopts the exit-reset intent only
   for disabled/manual ticks. BAD_CONFIG is not a reset. When the group's EV
   slot is absent (mode switch), the caller owns the same ctx reset.
3. The old header's "group slot caveat" described a baseline with no EV
   field; this baseline has the five-slot port with `g.ev`, so the comment
   now describes the current merge and the caller reset duty. The A11 test
   still rides the economic DECIDE slot because that keeps the group's P
   channel OK; it does not exercise the `g.ev` merge path.
4. `clang-format` 14 reports pre-existing comment-alignment violations in
   `cmd/iems/iems_strategy_port.h` (enum lines 33, 42-43). The changed struct
   block is clean, so unrelated lines were not reformatted.
5. No full ctest, no ASAN/TSAN, no v3 trace comparison, and no config
   loader/IO change, per the ticket's non-goals. No push or merge.
