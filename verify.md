# P5-03b c8 verify: coordinator five-slot cycle port

Unit goal. The coordinator gets a caller port that carries the strategy cfg,
a monotonic clock, grid q/pf/online, all_online and a pre-assembled five-slot
group. `apply_group` adopts the PF Q channel and the EV limit into new public
outputs, and the group alias reject now zeroes `final` so the adopted result
is decidable on every path. The old `evaluate_cycle_periods` entry keeps its
exact snapshot and behavior. `iems_strategy_config_t.u` is a struct, not a
union, so one cfg object carries the SOC, PF and EV families at once and
serves every slot of the group in the same tick.

Baseline `818d90ff` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c8/wt`, branch `worktree-P5-03b-c8`. Not pushed, not merged
to any shared branch.

## Commits

- Red `b1f63d61` tests only: the group alias-zero cases fail with
  "Memory is not equal"; the port target does not compile because
  `target_pcs_q_kvar`, `target_ev_limit_kw`, `has_ev_limit` and
  `iems_coordinator_evaluate_cycle_periods_port` do not exist.
- Green `4ed20402` port entry, Q/EV mapping, alias zero, docs.
- Red `507e31a1` one-cfg five-slot A2 test: against the union header the EV
  family wins, SOC reads active_soc = 1000 and P is -100, not -10.
- Green `0655d284` `u` becomes a struct; one cfg drives all five slots.
- Evidence this file.

Red logs: `/tmp/p5-03b-c8-verify/red-group-ctest.log` (4 alias cases fail),
`/tmp/p5-03b-c8-verify/red-port-build.log` (missing fields and function),
`/tmp/p5-03b-c8-verify/red-union-run.log` (union keeps one family; P=-100).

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

Direct binaries: coordinator 30/30, group 19/19.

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

## A2 one cfg, five real slots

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
  WAITING target 0, t 3000 gives ACTIVE target (1000 - 800) * 1 = 200. The cfg
  now supplies `max_load_kw = 1000` and `target_kw = 800` directly, matching
  the ctx values.
- Anti-rev PV `test_iems_coordinator_strategies.c` C1 vector: grid -20,
  pv 200, soc 96 at the coordinator ceiling, limit = 200 - (5 - (-20)) = 175.

`test_c8_a2_single_cfg_five_slots` uses one `iems_strategy_config_t` for the
whole sequence and one real five-slot group (SOC, economic, anti-rev, PF, EV).
The tick table feeds each adapter its golden vector:

| t (ms) | grid p | pv | ev | soc | asserted |
| --- | --- | --- | --- | --- | --- |
| 100 | -20 | 200 | 0 | 96 | anti-rev PV = 175 |
| 500 | 800 | 0 | 0 | 50 | SOC idle |
| 1000 | 800 | 0 | 1.5 | 19 | EV waiting 0 |
| 3000 | 800 | 0 | 1.5 | 19 | EV ACTIVE 200 |
| 4000 | 800 | 0 | 1.5 | 19 | SOC P = -10 and EV = 200 together |
| 10000 | 100 | 0 | 0 | 19 | PF Q = 1.5 with SOC P = -10 together |

The PF ctx is reset to the A3 fixture before its golden tick; the ctx is
caller-owned and the cfg is never swapped. Grid q 30 and pf 0.9 are filled on
every tick, online and all_online are true.

```
A2 t=100 anti-rev -> PV=175.000000 P=0.000000
A2 t=3000 EV -> EV=200.000000 has_ev=1
A2 t=4000 SOC+EV -> P=-10.000000 EV=200.000000 has_ev=1
A2 t=10000 SOC+PF -> P=-10.000000 Q=1.500000 EV=200.000000 has_ev=1 PV=0.000000
```

The t=4000 line proves SOC and EV adopt from the same cfg in one tick; the
t=10000 line proves SOC and PF do too. With the old union header the same
test is red (mutation f).

## A3 cfg with the default group

`test_c8_a3_cfg_with_default_group` passes the full cfg port with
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
| a apply_group does not map Q | A2 t=10000 Q 0 != 1.5, A6 Q 0 != 42 | mutation-a-q-not-mapped.log |
| b EV flag set without the bit | C5, A1, A3 has_ev false expected | mutation-b-ev-flag-without-bit.log |
| c now_ms guard removed | A5 0 != -1 | mutation-c-no-now-guard.log |
| d alias reject leaves final | C8-A7, A8b, C4-A6 memory differs | mutation-d-alias-keeps-final.log |
| e port cfg not forwarded | A2 t=3000 EV 0 != 200 | mutation-e-cfg-not-forwarded.log |
| f cfg is a union again (struct -> union) | A2 t=4000 P -100 != -10 | mutation-f-union-regression.log |

Restored-green logs: `mutation-<name>-restored.log`, each build rc 0, run
rc 0.

## Contract changes in existing tests

The existing tests and the port header changed as follows, each mandated by
the five-column rules or the design fix.

- `iems_strategy_group_step` alias reject now zeroes final (rule 4). The old
  A8b, C4-A6 and C4-A7 property assertions that final was untouched were
  updated to assert an all-zero output.
- `iems_coordinator_apply_group` no longer returns early on a non-OK group
  (rule 3). The old C5 test expected the previous outputs on non-OK; it now
  asserts the bit map from the zeroed final: P kept, PV = pv_kw, Q/EV
  cleared. This is the coordinator's A4 clarification.
- `cmd/iems/iems_strategy_port.h` changes `iems_strategy_config_t.u` from a
  union to a struct. All families coexist, so one cfg serves all slots. The
  adapter mapping code and the adapter tests are unchanged; a test that
  memset the cfg and fills one family still sees that family, and the
  single-cfg A2 test proves three families at once. The union-to-struct
  regression is mutation f.

## Diff size and residual risks

Production diff is 109 added and 32 removed lines across the two modules,
three headers and the port header. Tests add 448 lines for the A1-A7 matrix.
The combined diff is above the ticket's expected `<500` lines because the
port, the single-cfg A2 sequence and the EV/PF fixtures need more test code
than the production change itself (109 added lines).

Residual risks.

- `iems_strategy_config_t` grew from a union to the sum of all families, so
  a config now costs more stack and image space wherever it is held. The six
  guards, including check_stack_usage.py, pass; the shape is the design fix.
- PF core prewarm is caller state in the tests. A production caller must
  advance the PF ctx before the first port tick; the port does not fabricate
  it.
- `apply_group` now writes `target_pv_limit_kw = pv_kw` on a non-OK group.
  The old evaluate path cannot reach that branch, but a direct apply_group
  caller sees the new mapping.
- No app runtime, config loader, device write, or v3 trajectory comparison
  is wired (non-goals).
