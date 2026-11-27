# P5-03b c6 verify: PF strategy-port adapter

Unit goal: the group's PF Q slot gets a real strategy. `iems_pf_core_step` is
wrapped as an `iems_strategy_t`; the adapter maps the port clock, grid,
system and `u.pf` config onto the core, keeps the core state and caller-owned
unit/out arrays in `iems_pf_strategy_ctx_t`, publishes only the site-level
`pcs_q_kvar` (PCS_Q bit) and leaves the per-PCS allocation in `ctx->out_units`
for the consumer. The core rules are not copied.

Baseline: `integration-night-2026-11-27` `8f49f4fc`.
Worktree: `/tmp/iems-p5-03b-c6-pf/wt`; branch `worktree-P5-03b-c6-pf`.
Not pushed, not merged.

## Commits

- Red: `7432517963dc7c102992b4ee762cfaac03adc3cc` (header, red scaffold
  returning BAD_CONFIG, 13 acceptance cases, both CMake entries)
- Green: `bdb834407f9e504e2e269d339a9cc292ba390c07` (port mapping, cfg
  cache, Q-only output, DISABLED -> IDLE, BAD_CONFIG pass-through)
- Evidence: `f8fe0bcd8fbd127e6b465ee15e4949993fb27073` (first verify.md)
- Interrogation red: `a5f8392c0789304695e85afa244e767c55fddf2f` (15 cases;
  the three new ones fail against the old adapter)
- Interrogation green: `a5027a37d2f8d5530a825a7b69c4e3dfe9d1bcd8` (boundary
  cfg validation, shadow out array, now_s offset; 15/15)

## Interrogation fixes

1. Non-finite mapped cfg. `pf_cfg_finite()` validates `pf_target`,
   `pf_deadband` and `p_min_kw` with `isfinite` at the adapter boundary before
   the core call and before the auto_mode check
   (`cmd/iems/iems_pf_strategy.c:17-20,69-72`). The core state is not advanced
   on that path. The test sweeps the three fields across DISABLED, STANDBY and
   RUNNING; all 9 combinations are BAD_CONFIG with mask 0, and the pre-call
   core state is unchanged.
2. out_units shadow. The core now runs on a stack
   `shadow[IEMS_PF_ALLOC_MAX_UNITS]` (`:79`); `ctx->out_units` is passed as
   NULL only when the consumer supplied none, so the core's dispatch
   requirement is preserved (`:94`). The shadow is copied into
   `ctx->out_units` only when `decision.committed && out_count > 0`
   (`:96-102`), and `ctx->last_committed` / `ctx->last_out_count` report the
   tick (`cmd/iems/iems_pf_strategy.h:62-63`). A held tick, a zero commit and
   a failed allocation therefore leave the consumer array sentinels intact.
3. now_s offset. `now_s = clock.ts_ms / 1000 + 1` (`:82`), a uniform one
   second offset, so interval differences are preserved while ts 0 and 999
   no longer trip the core's `now_s == 0` guard. Tested at 0, 999 and 1000.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 data shape, static DECIDE strategy, 1 s period | `cmd/iems/iems_pf_strategy.h:52-64,67`, `cmd/iems/iems_pf_strategy.c:122-132` |
| 2 NULL self/in/out or in->cfg -> BAD_CONFIG; !auto_mode -> IDLE | `cmd/iems/iems_pf_strategy.c:57-77` |
| 2 non-finite pf_target/deadband/p_min_kw -> BAD_CONFIG on every path | `cmd/iems/iems_pf_strategy.c:17-20,69-72` |
| 2 cfg mapping (en_pf_ctrl = ctx->enabled) | `cmd/iems/iems_pf_strategy.c:25-32` |
| 2 core cfg: safety/command/gate values | `cmd/iems/iems_pf_strategy.c:39-52` |
| 2 cfg change keeps core state, rebuilds core cfg and cache | `cmd/iems/iems_pf_strategy.c:33-37,53` |
| 2 core input: clock/grid/system/q_avail/units/shadow out | `cmd/iems/iems_pf_strategy.c:78-95` |
| 2 write back next_state; copy on dispatch; BAD_CONFIG / DISABLED / OK | `cmd/iems/iems_pf_strategy.c:96-119` |
| 3 units/out/q_avail consumer contract, last_committed/last_out_count | `cmd/iems/iems_pf_strategy.h:20-25,52-64` |
| 4 pure, state only in ctx | no IO/alloc/clock call in the adapter |
| 5 enabled=false -> core DISABLED -> IDLE | `cmd/iems/iems_pf_strategy.c:108-111`, A1 |

## Commands and raw results

All commands run from `/tmp/iems-p5-03b-c6-pf/wt`. Logs in
`/tmp/p5-03b-c6-pf-verify/`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0 (configure.log)

cmake --build build --target test_iems_pf_strategy -j4
# rc=0 (build-*.log; no warnings from the adapter or its test)

LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_pf_strategy' --output-on-failure
```

Initial red run (`ctest-red.log`), rc=8: 13/13 failed on the scaffold's
`IEMS_STRAT_BAD_CONFIG`; A8 printed `OK=0 IDLE=0 BAD_CONFIG=10000 ...
counterexamples=10000`.

Interrogation red run (`fix-red.log`), rc=8: the 13 original cases pass, the
three new cases fail:

```
[  FAILED  ] test_a7_nonfinite_cfg
[  FAILED  ] test_now_s_offset
[  FAILED  ] test_out_units_lifecycle
0% tests passed, 1 tests failed out of 1
```

Green runs (`ctest-green.log`, `fix-green.log`), rc=0:

```
100% tests passed, 0 tests failed out of 1
```

Direct binary (`test-direct-green.log`), rc=0, 15/15:

```
[==========] tests: 15 test(s) run.
[  PASSED  ] 15 test(s).
```

Raw case log (`test-direct-green.log`), verbatim:

```
[A1] enabled=0 core=DISABLED result=IDLE reason=(none) q=0.000 mask=0x0 ts=10000 dispatched=0
[A2] enabled=1 core=STANDBY result=OK reason=pf:standby q=5.000 mask=0x2 ts=10000 dispatched=0
[A3] enabled=1 core=RUNNING result=OK reason=pf:running q=1.500 mask=0x2 ts=10000 dispatched=1
[A4-entry] enabled=1 core=FAULT result=OK reason=pf:fault q=0.000 mask=0x2 ts=10000 dispatched=0
[A4-ramp] enabled=1 core=FAULT result=OK reason=pf:fault q=2.000 mask=0x2 ts=10000 dispatched=1
[A5-target-0.8] enabled=1 core=STANDBY result=OK reason=pf:standby q=0.000 mask=0x2 ts=10000 dispatched=0
[A5-target-0.97] enabled=1 core=RUNNING result=OK reason=pf:running q=1.500 mask=0x2 ts=10000 dispatched=1
[A5-deadband-0.02] enabled=1 core=STANDBY result=OK reason=pf:standby q=10.000 mask=0x2 ts=101000 dispatched=0
[A5-deadband-0.005] enabled=1 core=RUNNING result=OK reason=pf:running q=7.500 mask=0x2 ts=101000 dispatched=1
[A5-pmin-2.5] enabled=1 core=STANDBY result=OK reason=pf:standby q=0.000 mask=0x2 ts=10000 dispatched=0
[A5-pmin-0.5] enabled=1 core=STANDBY result=OK reason=pf:standby q=7.000 mask=0x2 ts=10000 dispatched=0
[A5-hold-3] enabled=1 core=RUNNING result=OK reason=pf:running q=10.000 mask=0x2 ts=101000 dispatched=0
[A5-hold-0] enabled=1 core=RUNNING result=OK reason=pf:running q=11.500 mask=0x2 ts=101000 dispatched=1
[A6-idle] enabled=0 core=DISABLED result=IDLE reason=(none) q=0.000 mask=0x0 ts=10000 dispatched=0
[A6-standby] enabled=1 core=STANDBY result=OK reason=pf:standby q=5.000 mask=0x2 ts=10000 dispatched=0
[A6-fault] enabled=1 core=FAULT result=OK reason=pf:fault q=0.000 mask=0x2 ts=10000 dispatched=0
[A6-badcfg] enabled=1 core=RUNNING result=BAD_CONFIG reason=(none) q=0.000 mask=0x0 ts=10000 dispatched=0
[A7] NULL self/in/out/cfg -> BAD_CONFIG, no bits
[A7-nan] state=DISABLED field=pf_target -> result=BAD_CONFIG mask=0x0
[A7-nan] state=DISABLED field=deadband -> result=BAD_CONFIG mask=0x0
[A7-nan] state=DISABLED field=p_min_kw -> result=BAD_CONFIG mask=0x0
[A7-nan] state=STANDBY field=pf_target -> result=BAD_CONFIG mask=0x0
[A7-nan] state=STANDBY field=deadband -> result=BAD_CONFIG mask=0x0
[A7-nan] state=STANDBY field=p_min_kw -> result=BAD_CONFIG mask=0x0
[A7-nan] state=RUNNING field=pf_target -> result=BAD_CONFIG mask=0x0
[A7-nan] state=RUNNING field=deadband -> result=BAD_CONFIG mask=0x0
[A7-nan] state=RUNNING field=p_min_kw -> result=BAD_CONFIG mask=0x0
[out-dispatch] enabled=1 core=RUNNING result=OK reason=pf:running q=1.500 mask=0x2 ts=10000 dispatched=1
[out-hold] enabled=1 core=RUNNING result=OK reason=pf:running q=10.000 mask=0x2 ts=101000 dispatched=0
[out-failed] enabled=1 core=FAULT result=OK reason=pf:fault q=0.000 mask=0x2 ts=10000 dispatched=0
[now_s] enabled=1 core=STANDBY result=OK reason=pf:standby q=5.000 mask=0x2 ts=0 dispatched=0
[now_s] enabled=1 core=STANDBY result=OK reason=pf:standby q=5.000 mask=0x2 ts=999 dispatched=0
[now_s] enabled=1 core=STANDBY result=OK reason=pf:standby q=5.000 mask=0x2 ts=1000 dispatched=0
[A8] property 10k: OK=1914 IDLE=8086 BAD_CONFIG=0 dispatched=20 counterexamples=0
[A11] group result=IDLE reason=group:no-economic mask=0x2 q=5.000 p=0.000 ts=10000
```

`dispatched=1` means a real core dispatch was committed and copied. `mask=0x2`
is PCS_Q only. `core=` is the post-step core state.

## Independent hand calculations

Derived from the module headers and the ticket, not from a run of the
adapter. Values below use `tan(acos(0.97)) = 0.2506236243534685`.

A2 (STANDBY hold): `sigma=+1`; `qt = 10 * 0.2506236243534685 = 2.5062362435`;
`|q*sigma| = 0 <= qt`, so the decision is STANDBY/IN_BAND. The core STANDBY
branch publishes the delivered `cycle.q_last_cmd = 5.0`, not the decision's
ideal target. Result OK, Q=5.0, no dispatch.

A3 (RUNNING dispatch):
`qt = 100 * 0.2506236243534685 = 25.0623624353`,
`q_tol = min(0.5*25.0623624353, 0.30) = 0.30`,
`q_ref = clip(30, -(25.0623624353-0.30), +(25.0623624353-0.30)) =
24.7623624353`, `q_target = 24.7623624353`.
`ff = q_load - q_target = 30 - 24.7623624353 = 5.2376375647`.
`gain_eff = clip(1.5*sqrt(acos(0.9)/acos(0.97)), 0.3, 1) = clip(2.0329, 0.3, 1)
= 1.0`. `q_fb = 1.0*(30 - 24.7623624353)*0.30 = 1.5712912694`.
Before the first gain identification `g_use = 2.0`, so
`m = (5.2376375647 + 1.5712912694)/2 = 3.4044644170`. With `q_avail=50`,
`ramp_max = 50*0.03 = 1.5`, and `|3.4044644170 - 0| > 1.5` gives `q_cmd = 1.5`.
One 100 kVA unit (`c = sqrt(100^2 - 0) = 100`, `w_c = 100`) gets
`pct = 1.5/100*100 = 1.5`, `actual_q = 1.5`; `q_last = 1.5*max(1.0,0.5) = 1.5`.
Result OK, Q=1.5, out_units written and copied.

A4 (FAULT): the entry tick does not ramp (v3 breaks out of the switch), so
Q=0 and out_units is untouched. On the next FAULT tick with a pre-warmed
`q_cmd_model=4.0`, the ramp applies `4.0 * 0.5 = 2.0`; one 100 kVA unit gives
`pct = 2.0`, `actual_q = 2.0`, so Q=2.0.

A5 mappings:
- pf_target: `qt(0.8) = 100*tan(acos(0.8)) = 75`, `q=30` in band -> STANDBY
  Q=0; `qt(0.97) = 25.0623624353`, out of band with `start_delay_s=0` ->
  RUNNING and the same command as A3 -> Q=1.5.
- deadband: `0.99 == 0.97 + 0.02` is not over-compensated, so the gate exits
  to STANDBY with Q=10; with `0.005`, `0.99 > 0.975`, the soft backoff gives
  `10*0.75 = 7.5`.
- p_min: `|1| < 2.5` is LOW_POWER and the zero commit gives Q=0; with 0.5,
  `|1| >= 0.5` and in-band STANDBY holds Q=7.
- hold: `now_s=101`, `hold_since_s=100`, `hold_s=3`; `101-100=1 < 3` fires
  HOLD, Q=`q_last_cmd=10`. With `hold_s=0` the hold gate is disabled, the
  settled output proceeds, `q_load = 30+10 = 40`,
  `ff = 40-24.7623624353 = 15.2376375647`, `q_fb = 1.5712912694`, identified
  `g_use = max(1.0,0.5) = 1.0`, so `m = 16.8089288340`; the 1.5 ramp gives
  `q_cmd = 10+1.5 = 11.5`.
- A11: the group has no P source, so it synthesizes IDLE with
  `group:no-economic`; the PF step returns OK and the group merges only the Q
  bit and Q value (Q=5, mask 0x2), leaving P/PV/PF/EV zero.

Boundary-cfg tests: the three mapped doubles are NaN one at a time on the
DISABLED, STANDBY and RUNNING carried states. Each returns BAD_CONFIG before
the core call, so the carried state is unchanged and no bit is written.

out_units lifecycle: a RUNNING dispatch (Q=1.5) copies one entry and sets
`last_committed=true`, `last_out_count=1`; a gate HOLD tick keeps the
sentinels and reports false/0; a RUNNING tick whose only unit is
`failed=true` ends in NO_DISPATCH/FAULT (site Q=0) and also keeps the
sentinels and false/0, which is the case the old direct-array pass corrupted.

now_s: ts 0, 999 and 1000 all map to a positive now_s (1, 1, 2) and produce
STANDBY OK with Q=5, preserving ts_ms in the output.

A8 property: 10k deterministic pseudo-random ticks over cfg, measurement,
units, online flags, `enabled` and `auto_mode`. It asserts the result is one
of OK/IDLE/BAD_CONFIG, no bit outside PCS_Q, finite Q, `ts_ms == clock.ts_ms`,
zero P/PV/PF/EV fields, and same-state/same-input replay equality. Result:
`OK=1914 IDLE=8086 BAD_CONFIG=0 dispatched=20 ... counterexamples=0`.
BAD_CONFIG is 0 because every generated cfg/measurement value is finite and
the unit array is always structurally valid.

## Mutation table (ticket A9 plus the interrogation fixes)

Each mutation was applied to the green `cmd/iems/iems_pf_strategy.c`, rebuilt,
run with the focused ctest, then restored with `git checkout --` and rebuilt
green. All logs are in `/tmp/p5-03b-c6-pf-verify/`.

| # | mutation | red case(s) | ctest rc | log |
| --- | --- | --- | --- | --- |
| a | OK path writes `PCS_Q \| PCS_P` | `test_a6_only_q_bits_and_clock` plus A2/A3/A4/A5/A8 (9 total) | 8 | `mutation-a.log` |
| b | DISABLED returns OK with the Q bit | `test_a1_disabled_is_idle`, `test_a6_only_q_bits_and_clock`, `test_a8_property_10k` | 8 | `mutation-b.log` |
| c | core input `q_avail_kvar = 0.0` | `test_a3_running_dispatches`, `test_a5_hold_gate`, `test_a5_pf_target_selects_band`, `test_out_units_lifecycle` | 8 | `mutation-c.log` |
| d | safety and gate `hold_s` mapped to 0 | `test_a5_hold_gate`, `test_out_units_lifecycle` | 8 | `mutation-d.log` |
| e | non-finite cfg validation removed | `test_a7_nonfinite_cfg` | 8 | `mutation-e.log` |
| f | consumer out array passed directly, no commit gate | `test_out_units_lifecycle` | 8 | `mutation-f.log` |

Restore: `mutation-restored.log` -> `100% tests passed, 0 tests failed out of
1`, rc=0.

## Guards

All from `/tmp/iems-p5-03b-c6-pf/wt`, rc=0 each:

| script | rc | tail |
| --- | --- | --- |
| `ci/scripts/check_no_dynamic_memory.py --root .` | 0 | No new violations |
| `ci/scripts/check_stack_usage.py --root .` | 0 | No new violations |
| `ci/scripts/check_alloc_null.py --root .` | 0 | No violations |
| `ci/scripts/check_component_boundary.py --root .` | 0 | clean |
| `ci/scripts/check_plane_isolation.py --root .` | 0 | No new violations |
| `ci/scripts/check_open_closed_plugins.py --root .` | 0 | No new violations |

Logs: `guard-check_*.log`.

## Deviations and open decisions

- Diff size is 903 added lines of code and tests (206 non-test), above the
  ticket's "<400" expectation; the 15-case suite is 693 lines.
- The static `iems_strategy_t` tickets one process to one PF context.
- `ts_ms` is set from the port clock on IDLE and BAD_CONFIG as well as OK.
  Non-OK outputs carry no bits and the group ignores them.
- The first A5-hold-0 hand calculation used the pre-identification effective
  gain (2.0) and expected 8.5. The core uses `max(plant_gain_id, 0.5)=1.0`
  once the gain is identified (`gain_ever_id=true`), so the spec-derived
  value is 11.5; the test asserts 11.5 and the arithmetic is above.
- The A5-hold/A3 trig constants were corrected in this follow-up: the exact
  `tan(acos(0.97))` is 0.2506236243534685, not the earlier rounded 0.2508.
  The expected Q values (1.5 and 11.5) are unchanged.
- No core/port/group file was modified. No v3 trajectory diff, no config
  loading, no coordinator wiring, no per-PCS port output (out of scope).
