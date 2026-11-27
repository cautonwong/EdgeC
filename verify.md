# P5-03b c8 verify: coordinator five-slot cycle port

Unit goal. The coordinator gets a caller port that carries the strategy cfg,
a monotonic clock, grid q/pf/online, all_online and a pre-assembled five-slot
group. `apply_group` adopts the PF Q channel and the EV limit into new public
outputs, and the group alias reject now zeroes `final` so the adopted result
is decidable on every path. The old `evaluate_cycle_periods` entry keeps its
exact snapshot and behavior.

Baseline `818d90ff` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c8/wt`, branch `worktree-P5-03b-c8`. Not pushed, not merged
to any shared branch.

## Commits

- Red `b1f63d61` tests only: the group alias-zero cases fail with
  "Memory is not equal"; the port target does not compile because
  `target_pcs_q_kvar`, `target_ev_limit_kw`, `has_ev_limit` and
  `iems_coordinator_evaluate_cycle_periods_port` do not exist.
- Green `4ed20402` port entry, Q/EV mapping, alias zero, docs.
- Evidence this file.

Red logs: `/tmp/p5-03b-c8-verify/red-group-ctest.log` (4 alias cases fail),
`/tmp/p5-03b-c8-verify/red-port-build.log` (missing fields and function).

## Acceptance commands and raw results

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_coordinator_strategies test_iems_strategy_group \
  test_iems_coordinator_settings test_iems_energy_strategy test_iems_tou_demand \
  test_iems_business_engines -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R \
  'test_iems_coordinator_strategies|test_iems_strategy_group|test_iems_coordinator_settings|test_iems_energy_strategy|test_iems_tou_demand|test_iems_business_engines' \
  --output-on-failure
```

Build rc 0, no warnings (`/tmp/p5-03b-c8-verify/final-build.log`).

```
1/6 Test #132: test_iems_business_engines .........   Passed
2/6 Test #135: test_iems_tou_demand ...............   Passed
3/6 Test #136: test_iems_coordinator_settings .....   Passed
4/6 Test #144: test_iems_strategy_group ...........   Passed
5/6 Test #145: test_iems_coordinator_strategies ...   Passed
6/6 Test #302: test_iems_energy_strategy ..........   Passed
100% tests passed, 0 tests failed out of 6
```

Direct binaries: coordinator 33/33, group 19/19.

| Guard | rc | Log |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | guard-check_no_dynamic_memory.log |
| check_stack_usage.py | 0 | guard-check_stack_usage.log |
| check_alloc_null.py | 0 | guard-check_alloc_null.log |
| check_component_boundary.py | 0 | guard-check_component_boundary.log |
| check_plane_isolation.py | 0 | guard-check_plane_isolation.log |
| check_open_closed_plugins.py | 0 | guard-check_open_closed_plugins.log |

All logs live in `/tmp/p5-03b-c8-verify/`.

## A1 old path unchanged

`evaluate_cycle_periods` forwards `evaluate_cycle_periods_port(..., NULL)`;
the port field assignments fall back to the old constants (`ts_ms 0`, grid
q/pf 0, online/all_online 1, cfg NULL). `test_c8_a1_port_null_matches_old`
runs the old and the NULL-port entry on identical fresh coords and asserts
`assert_memory_equal(&old_coord, &port_coord, sizeof)` plus Q=0,
EV=0, has_ev=false.

```
A1 old rc=0 port rc=0 P=100.000000 PV=0.000000 Q=0.000000 EV=0.000000 has_ev=0
```

All pre-existing coordinator and group tests stayed green. The old evaluate
path's two-slot group can only return OK (economic returns non-OK only for a
NULL table with count > 0, which evaluate rejects first; anti-rev returns
non-OK only without a desired P bit, and an OK economic always sets it), so
removing the early return in `apply_group` cannot change the old entry.

## A2 five real slots

Golden values come from the adapter tickets, not from this implementation.

- SOC `test_iems_soc_strategy.c` A2: cfg enable true, active 20, inactive 25,
  charge 10, debounce 3000. Original ticks 0, 1000, 3999, 4000 ms. The port
  rejects `now_ms == 0` with a cfg, so only the initial idle tick moves from 0
  to 500 ms. The delay window stays 1000 -> 4000: pending starts at 1000, 3999
  is short by 1 ms, 4000 is ACTIVE with P = -charge = -10.
- PF `test_iems_pf_strategy.c` A3: ts 10000, grid p 100, q 30, pf 0.9,
  q_avail 50, one 100 kVA unit, cfg 0.97/0.02/2.5/cycle 2/start 2/hold 3,
  core prewarmed RUNNING. Q = q_avail ramp 50 * 0.03 = 1.5.
- EV `test_iems_ev_strategy.c` A3: two ticks, t 1000 with cp 1.5 gives
  WAITING target 0, t 3000 gives ACTIVE target floor((1000 - 800) * 1) = 200.
- Anti-rev PV `test_iems_coordinator_strategies.c` C1 vector: grid -20,
  pv 200, soc 96 at the coordinator ceiling, limit = 200 - (5 - (-20)) = 175.

The port takes one `iems_strategy_config_t`, whose `u` is a union of
per-strategy fields, so one cfg carries one kind. The A2 evidence therefore
runs four scenarios, each with the five-slot real group and the cfg of the
adapter it pins (SOC, PF, EV, SOC for anti-rev). The grid samples differ
between adapter goldens, so each value is asserted on the tick that feeds its
own golden sample.

```
A2a soc ticks 500/1000/3999/4000 -> P=-10.000000 Q=0.000000 EV=16.000000 has_ev=1 PV=0.000000
A2b PF A3 -> P=0.000000 Q=1.500000 EV=0.000000 has_ev=0
A2c EV A3 t=3000 -> P=0.000000 Q=0.000000 EV=200.000000 has_ev=1
A2d anti-rev pv=200 grid=-20 soc=96 -> P=0.000000 PV=175.000000 Q=0.000000 EV=0.000000 has_ev=0
```

In A2a the Q channel is switched off through `pf.ctx.enabled = false`, and
the EV adapter reads the SOC cfg union as `max_load_kw = 20`,
`target_kw = 25`, so with cp 0 it still publishes the EV minimum 16. In A2b
and A2c the unused adapters are disabled through their ctx switch.

## A3 cfg with the default group

`test_c8_a3_cfg_with_default_group` passes the SOC cfg port with
`group = NULL` and compares the whole coord against the old entry on the
same vector. The default two slots ignore cfg, Q stays 0 and has_ev false.

```
A3 cfg+group NULL -> P=-100.000000 PV=0.000000 Q=0.000000 EV=0.000000 has_ev=0
```

## A4 alias group

`test_c8_a4_alias_group_maps_fallback`: group has `pf == ev` (one counting
fake). The group returns BAD_CONFIG with an all-zero final and zero calls;
evaluate returns 0 (old semantics ignore the group result). With a coord
pre-set to P=5 and PV=6, the bit map keeps P=5, falls PV back to pv_kw=7,
clears Q to 0 and has_ev to false. This matches the coordinator's
clarification that the alias path maps from the zeroed final.

```
A4 alias ev==pf -> rc=0 calls=0 P=5.000000 PV=7.000000 Q=0.000000 EV=0.000000 has_ev=0
```

## A5 port guards

`test_c8_a5_port_guards`, counting fake. With cfg present and `now_ms = 0`
the call returns -1, the coord bytes are unchanged (`assert_memory_equal`
against the pre-call copy) and the slot is not called. `periods == NULL` with
count 1 returns -1 the same way. With cfg NULL and now_ms 0 the call runs the
old path and the slot is called once.

## A6 bit gates value

`test_c8_a6_bit_gates_value`: fake strategies return OK with Q value 42 and
EV value 77. With no Q/EV bits the coord gets Q=0, EV=0, has_ev=false; with
the bits set the same values become 42 and 77 with has_ev=true.

```
A6 no Q/EV bits, values 42/77 -> P=10.000000 Q=0.000000 EV=0.000000 has_ev=0
A6 with Q/EV bits, values 42/77 -> Q=42.000000 EV=77.000000 has_ev=1
```

## A7 alias zeroes final

`test_c8_a7_alias_zeroes_final` prefills final with 0xAA, aliases ev==pf,
and asserts the render after the call is all zero with zero strategy calls.
The same contract is asserted in the updated `test_a8b`, `test_c4_a6` and
the 10k property alias branch.

```
C8-A7 seq= rc=3 result=0 mask=0x00 p=0.0 q=0.0 pv=0.0 pf=0.00 ev=0.0 ts=0 reason=(null)
```

## Mutation table

Each mutant was applied to the committed green tip, built, run, then the
file was restored with `git checkout` and both the build and the test were
re-run green.

| Mutant | Red case | Log |
| --- | --- | --- |
| a apply_group does not map Q | A2b Q 0 != 1.5, A6 Q 0 != 42 | mutation-a-q-not-mapped.log |
| b EV flag set without the bit | C5, A1, A2b has_ev false expected | mutation-b-ev-flag-without-bit.log |
| c now_ms guard removed | A5 0 != -1 | mutation-c-no-now-guard.log |
| d alias reject leaves final | C8-A7, A8b, C4-A6 memory differs | mutation-d-alias-keeps-final.log |
| e port cfg not forwarded | A2a P -100 != -10, A2b Q 0 != 1.5, A2c has_ev | mutation-e-cfg-not-forwarded.log |

Restored-green logs: `mutation-<name>-restored.log`, each build rc 0, run
rc 0.

## Contract changes in existing tests

Two existing expectations changed with the ticket contract, both mandated by
the five-column rules.

- `iems_strategy_group_step` alias reject now zeroes final (rule 4). The old
  A8b, C4-A6 and C4-A7 property assertions that final was untouched were
  updated to assert an all-zero output.
- `iems_coordinator_apply_group` no longer returns early on a non-OK group
  (rule 3). The old C5 test expected the previous outputs on non-OK; it now
  asserts the bit map from the zeroed final: P kept, PV = pv_kw, Q/EV
  cleared. This is the coordinator's A4 clarification.

## Diff size and residual risks

Production diff is 104 added and 31 removed lines across the two modules and
two headers. Tests add 529 lines for the A1-A7 matrix. The combined diff is
above the ticket's expected `<500` lines because the A2 evidence needs four
per-vector scenarios and the EV/PF fixtures.

Residual risks.

- One cfg per call is a union, so a five-slot group can carry the cfg of only
  one strategy kind. The port shape is the ticket's; changing it would be a
  new slice.
- PF core prewarm is caller state in the tests. A production caller must
  advance the PF ctx before the first port tick; the port does not fabricate
  it.
- `apply_group` now writes `target_pv_limit_kw = pv_kw` on a non-OK group.
  The old evaluate path cannot reach that branch, but a direct apply_group
  caller sees the new mapping.
- No app runtime, config loader, device write, or v3 trajectory comparison
  is wired (non-goals).
