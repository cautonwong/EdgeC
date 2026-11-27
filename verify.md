# P5-03c EV-overload verification (2026-11-27)

Unit goal: replace `iems_ev_capacity` with `iems_ev_overload`, a pure live-v3
overload state machine. Grid >= threshold latches; 3000 ms from the latch
edge sets active; every over-limit tick refreshes `last_over`; below the
threshold clears the latch and clears active 5000 ms after the last over-limit
tick. Typed decision and next state, no cap, no pile allocation, no IO.

Supersedes `p5-03c-ev-cap-2026-11-27.md` and the previous `verify.md`.

- Worktree `/tmp/iems-p5-03c-ev-cap/wt`, branch `worktree-P5-03c-ev-cap`
- Base `feat/iems` `58c2998b`
- Red commit `1c7a5f9d` (new tests + stub, old capacity files deleted)
- Green commit `859857ee` (state machine implementation)

## Live v3 source of truth

`/home/edge/iems_v3/src/ems/strategy/strategy_chargingpile.c`:

- `#if 0` opens at line 498. The dead `ChargingPilesControl_GetPileMaxAllowPower`
  body is 499-559 and `#endif` is 559. The old ticket's `:499-557` citation is
  this dead block; it is not parity source and nothing from it is migrated.
- `ChargingPilesControl_OverloadCheck` starts at 560 and ends at 608 (next
  function starts at 610). The ticket cites `:558-608`; `rg` on the checked-in
  file shows the ranges are shifted by two lines (498/559 dead, 560-608 live).
  The same live function is cited either way.
- Key live lines: 579 `grid_power >= grid_threshold`; 581
  `overload_recover_time = now`; 587 `now - OverloadTime >= 3000`; 601
  `now - overload_recover_time >= 5000`.

Mapping to the module:

- `>=` overload, equality included (v3:579).
- `last_over_ms` refreshed on every over-limit tick (v3:581, recover time).
- `latched`/`since_ms` set on the first over-limit tick; active set once
  `now - since >= enter_delay` (v3:583-590). v3 clears its `OverloadFlag` when
  the enter delay elapses and sets it again on the next tick, so the module
  re-latches during a sustained overload while `active` stays set.
- Below the threshold the latch clears; active clears once
  `now - last_over >= recover_delay` (v3:592-604).

## Files replaced

- Removed `cmd/iems/iems_ev_capacity.{h,c}`, `tests/test_iems_ev_capacity.c`
- Added `cmd/iems/iems_ev_overload.{h,c}`, `tests/test_iems_ev_overload.c`
- `cmd/iems/CMakeLists.txt` and `tests/CMakeLists.txt` point at the new module
  and target; no compatibility layer remains.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-cap/wt`. Build parallelism is `-j2`.

```sh
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
configure rc=0

# red commit 1c7a5f9d (stub implementation)
$ cmake --build build --target test_iems_ev_overload -j2
build rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
      -R 'test_iems_ev_overload' --output-on-failure
1/1 Test #139: test_iems_ev_overload ............***Failed    0.01 sec
[  FAILED  ] test_a2_first_overload_latches
[  FAILED  ] test_a3_enter_boundary
[  FAILED  ] test_a4_recover_boundary
[  FAILED  ] test_a5_last_over_renewal
[  FAILED  ] test_a6_reoverload_before_recovery
[  FAILED  ] test_a7_strict_boundary
[  FAILED  ] test_a8_clock_backwards
[  FAILED  ] test_a9_bad_config
[  FAILED  ] test_a10_property_10k
0% tests passed, 1 tests failed out of 1
ctest rc=8
# raw: /tmp/p5-03c-ev-overload-verify/red-ctest.log

# green commit 859857ee
$ cmake --build build --target test_iems_ev_overload -j2
build rc=0
$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
      -R 'test_iems_ev_overload' --output-on-failure
1/1 Test #139: test_iems_ev_overload ............   Passed    0.01 sec
100% tests passed, 0 tests failed out of 1
ctest rc=0
# raw: /tmp/p5-03c-ev-overload-verify/green-ctest.log

$ LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_overload
direct rc=0
# raw, 10000 per-tick lines: /tmp/p5-03c-ev-overload-verify/green-direct.log
```

Selected raw ticks from the green direct run:

```text
[A3-3000ms] grid=1000.000 thr=1000.000 in={latched=1 since=1000 active=0 last_over=3999} now=4000 -> active=1 latched=0 reason=ACTIVE next={latched=0 since=1000 active=1 last_over=4000}
[A4-4999ms] grid=900.000 thr=1000.000 in={latched=0 since=0 active=1 last_over=1000} now=5999 -> active=1 latched=0 reason=RECOVERING next={latched=0 since=0 active=1 last_over=1000}
[A4-5000ms] grid=900.000 thr=1000.000 in={latched=0 since=0 active=1 last_over=1000} now=6000 -> active=0 latched=0 reason=OK next={latched=0 since=0 active=0 last_over=1000}
[A5-over-4000] grid=1100.000 thr=1000.000 in={latched=1 since=2000 active=1 last_over=2000} now=4000 -> active=1 latched=1 reason=ACTIVE next={latched=1 since=2000 active=1 last_over=4000}
[A5-8999] grid=900.000 thr=1000.000 in={latched=1 since=2000 active=1 last_over=4000} now=8999 -> active=1 latched=0 reason=RECOVERING next={latched=0 since=2000 active=1 last_over=4000}
[A10] property 10k: active_ticks=9415 backwards_ticks=993 violations state=0 reason=0 active=0 latch=0 last_over=0
```

Five guards, all rc=0 (`/tmp/p5-03c-ev-overload-verify/guards.log`):

```text
check_no_dynamic_memory    rc=0  No new violations
check_stack_usage          rc=0  No new violations
check_alloc_null           rc=0  No violations
check_component_boundary   rc=0  clean
check_plane_isolation      rc=0  No new violations
```

## Hand derivations (independent of the implementation)

- A3 enter boundary: latch edge `since_ms = 1000`, `enter_delay_ms = 3000`.
  The first tick with `now >= since` and `now - since >= 3000` is
  `now = 1000 + 3000 = 4000`. At `now = 3999`, `3999 - 1000 = 2999 < 3000`,
  so it is still PENDING. A3 asserts ACTIVE at 4000, A2 asserts PENDING at
  3999.
- A4 recover boundary: `last_over_ms = 1000`, `recover_delay_ms = 5000`.
  At `now = 5999`, `5999 - 1000 = 4999 < 5000`, so active stays set and the
  reason is RECOVERING. At `now = 6000`, `6000 - 1000 = 5000 >= 5000`, so
  active clears; the decision's active is false and the reason is OK (see the
  deviation on the clearing-tick reason).
- A5 renewal: over-limit ticks at 2000 and 4000 set `last_over_ms` to 2000 and
  then 4000. The first recovery tick is therefore `4000 + 5000 = 9000`; at
  8999 the elapsed time is 4999, so the tick is still RECOVERING. A stale
  `last_over` of 1000 or 2000 would have cleared active at 6000 or 7000.
- Equality: `grid_kw = 1000.0` and `threshold = 1000.0` satisfy
  `1000 >= 1000`, so it latches (A2, A7). `999.999` does not.

## Mutation results

Each mutation was applied to `cmd/iems/iems_ev_overload.c`, the focused target
was rebuilt, ctest was run, then the file was restored with `git checkout` and
the green run repeated. Logs live in `/tmp/p5-03c-ev-overload-verify/`.

| # | Mutation | Red tests | restore |
| --- | --- | --- | --- |
| A | `grid_kw >= threshold` -> `>` | A2, A3, A7, A9, A10 (rc=8) | rc=0 |
| B | enter delay -> immediate (`if (true)`) | A2, A5, A6, A7, A8, A9, A10 (rc=8) | rc=0 |
| C | recover delay removed (`if (st.active)`) | A4, A5, A6, A8, A10 (rc=8) | rc=0 |
| D | `last_over` refreshed only at the latch edge | A2, A3, A5, A8, A10 (rc=8) | rc=0 |

Logs: `mutation-a-ge.log`, `mutation-b-enter-immediate.log`,
`mutation-c-recover-immediate.log`, `mutation-d-last-over-stale.log`.

## Deviations from the ticket/v3

1. **Clearing-tick reason.** Business rule 4 says the tick that clears active
   after the recover delay reports `RECOVERING`; acceptance A4 says at
   `now = 6000` the decision is `active=false, reason=OK`. The ticket is
   internally inconsistent. Implemented A4 (clearing tick reason OK), which
   also makes reason a pure function of the output state and matches the
   `iems_soc_keep` house pattern (the clearing tick reports the condition, not
   the pending phase). Flagged to the batch owner. To switch to rule 4, change
   the below-threshold reason assignment to remember that it cleared this tick
   and update the A4-5000ms expectation to RECOVERING.
2. **Clock regression.** v3 uses `uint32_t` subtraction; a backwards clock
   wraps and would enter or recover immediately. Spec rule 6 mandates no
   enter/recover on `now < since` or `now < last_over`, implemented with the
   guarded subtraction shown in the code. This is the only intentional
   semantic difference from raw v3.
3. **"Delay overflow cannot be represented".** Both delays are `uint64_t` and
   are only used in `now - since` / `now - last_over` under a `now >= ...`
   guard, so no representable delay can overflow. There is no rejection path
   to implement; this input clause has no observable case.
4. **Defaults.** v3's 3000/5000 are documented in the header as caller
   settings. The pure module does not hardcode them.
5. **BAD_CONFIG fields.** Rule 5 pins `active=false` and `next_state == input
   state`; `decision.latched` mirrors `next_state.latched`. When the input
   state has `active=true`, `decision.active` is false while
   `next_state.active` stays true, as rule 5 requires.
6. **Line offsets.** The ticket cites live `:558-608` and dead `:499-557`;
   the file in `/home/edge/iems_v3` has dead 498-559 and live 560-608.
7. **A8 "state kept" scope.** On a backwards over-limit tick, rule 3 and the
   invariant "last_over_ms is now_ms on every over-limit tick" require
   `last_over_ms = now_ms`; A8's "state kept" is read as latched/since/active
   only, and the test asserts `last_over=500` for `now=500`. On a backwards
   below-threshold tick, rule 3 and the invariant clear `latched` while active
   stays set; "state kept" there is read as no enter/recover (active kept),
   not as freezing the latch. A full-state freeze on a backwards clock would
   contradict rules 3 and the invariants and needs a spec amendment first.

## Residuals

- The module is pure and not wired to the coordinator/app; wiring is a
  non-goal for this slice.
- No v3 trace parity (P0-04a is a non-goal).
- `docs/design/strategy-classification.tsv` still carries the `ev_capacity`
  row naming `iems_strategy_ev_capacity`; untouched per scope. The superseded
  ticket remains marked superseded.
- Diff vs the previous capacity head `791f5701`: 617 insertions, 605
  deletions. That exceeds the ticket's ~500-line `/interrogate` trigger, so
  the ticket requires `/interrogate` before entering `feat/iems`.
- Per the unit brief only the focused target and the five guards ran. No full
  ctest, ASAN, fanalyzer or arch gates. No push.

## For the verifier

Re-run the focused command and the guards; then independently derive one
value from the ticket (A3 at 3000 ms or A4 at 5000 ms) using the hand
derivations above. The expected values in the tests come from the five-column
spec, not from a run of the implementation: the red commit contains the tests
and only a stub.

## Post-handback doc corrections (2026-11-27)

- Exact live v3 lines: live `ChargingPilesControl_OverloadCheck` is `strategy_chargingpile.c:560-608`; the dead `GetPileMaxAllowPower` body is `:499-558` inside `#if 0` (`:498-559`). The header now cites these.
- Clearing-tick reason: the tick that clears `active` after the recover delay reports `active=false`, `reason=OK` (option A). Ticket rule 4 was amended; this also matches the `iems_soc_keep` pattern and keeps reason a pure function of the output state.
- Clock regression reading: only the enter/recover delay transitions are gated by `now >= since` / `now >= last_over`; the latch and `last_over` still follow the current grid (v3 refreshes the recover timer on every overload tick and clears the latch on every below-threshold tick). Ticket rule 6 and the invariant were amended to say exactly this.

## Post-interrogation (2026-11-27)

The EV overload adversary found no behavioral findings: 3,000,000-tick differential against the verbatim live v3 function (0 mismatches), 5,691,840 exhaustive invariant checks (0 failures), and all four mutations reproduced. Corrected the header's clock sentence: each guard only blocks its own delay (enter vs since, recover vs last_over); the latch and last_over stay grid-driven. The verify.md deviation text about the clearing tick predates the ticket amendment; rule 4 now requires active=false/reason=OK, which the code does.
