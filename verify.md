# P5-03c EV-fix-2 verify: AVG no_weight and raw FOLLOW_NEED need (2026-11-28 night batch)

Worktree `/tmp/iems-p5-03c-ev-fix2/wt`, branch `worktree-P5-03c-ev-fix2`,
base `integration-night-2026-11-27` tip `73211bfc`. Not pushed, not merged.
Files changed: `cmd/iems/iems_ev_alloc_plan.{c,h}`,
`cmd/iems/iems_ev_alloc_follow_need.{c,h}`, `cmd/iems/iems_ev_hub_step.h`,
`cmd/iems/iems_microgrid_coordinator.h`,
`cmd/iems/iems_bess_expansion_state.h`,
`tests/test_iems_ev_alloc_plan.c`, `tests/test_iems_ev_alloc_follow_need.c`,
and this verify file.

- Red commit `06dc14eb`: the updated tests only.
- Green commit `135505c9`: implementation and header contracts.
- The docs commit adds this file; the final tip is reported in the handback.

## Goal

Two behavior fixes and four contract records from the EV fix review:

1. AVG `no_weight` (total_weight <= 0, every online pile idle) must skip base
   and keep the v3 NaN-path result: assigned all 0, remaining
   max(limit - offline_total, 0), no_weight true.
2. FOLLOW_NEED must sum the raw need (v3:683 adds every online need_power
   without a positivity test), and must not clamp the need it receives; only
   `need > 0` piles take the ratio arm.
3. Record in headers: the AVG negative-need clamp and its multi-pile
   consequences, the hub's NO_STRATEGY write-plan ownership, the old
   coordinator entry's s_kva = 0, and the BESS enable reset deviation.

## Commands and raw results

All commands ran in `/tmp/iems-p5-03c-ev-fix2/wt`:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_alloc_plan test_iems_ev_alloc_follow_need -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib \
  ctest --test-dir build -R 'test_iems_ev_alloc_plan|test_iems_ev_alloc_follow_need' \
        --output-on-failure
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_alloc_plan
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_ev_alloc_follow_need

python3 ci/scripts/check_no_dynamic_memory.py --root .
python3 ci/scripts/check_stack_usage.py --root .
python3 ci/scripts/check_alloc_null.py --root .
python3 ci/scripts/check_component_boundary.py --root .
python3 ci/scripts/check_plane_isolation.py --root .
python3 ci/scripts/check_open_closed_plugins.py --root .
```

Configure rc=0. Build rc=0 at red and green.

### Red first (tests only, implementation at `73211bfc`)

Focused ctest rc=8. A2's expected value is the v3 hand calculation
100*50/30, not a run of EdgeC.

```
MISMATCH A9 assigned0 stays 0 actual=5.000000000000 expected=0.000000000000
[  FAILED  ] test_a9_avg_no_weight_skips_base
MISMATCH A10 A = 100*50/30 actual=100.000000000000 expected=166.666666666667
[  FAILED  ] test_a10_follow_need_raw_need_sum
A7 property cases=10000 failing_cases=29 failures=41
[  FAILED  ] test_a7_property_10k
```

Module direct: `test_a9_negative_need_raw_sum` fails at the status assert
(`1 != 0`, i.e. BAD_CONFIG from the old negative-need rejection). The old
suite had 9/10 passing.

The A11 record test (`test_a11_avg_negative_need_clamp_record`) is green
before implementation on purpose: it pins the clamp path that already exists
in EdgeC and records where v3 differs. The behavioral red gates are plan A9,
plan A10, the property oracle, and module A9.

### Green

ctest rc=0, 2/2 tests passed. Direct binaries rc=0:
`test_iems_ev_alloc_plan` 13/13, `test_iems_ev_alloc_follow_need` 10/10.

```
A9 AVG no_weight strategy=AVG count=1 limit=100 offline=0
  first_pass(status=0 no_weight=1)=[0] base=skipped
  status=0 remaining=100 idle=0 no_weight=1 final=[0]
A10 raw total_need = 50 + -20 = 30
A10 FOLLOW_NEED raw need strategy=FOLLOW_NEED count=2 limit=100 offline=0
  first_pass(status=0 no_weight=0)=[166.667, 1] base=skipped
  status=0 remaining=0 idle=0 no_weight=0 final=[166.666666667, 1]
A11 AVG negative need clamped strategy=AVG count=2 limit=60 offline=0
  first_pass(status=0 no_weight=0)=[45.2174, 0] base=ran
  status=0 remaining=13.7826086957 idle=0 no_weight=0 final=[45.2173913043, 1]
A7 property cases=10000 failing_cases=0 failures=0
```

Module direct:

```
A9 count=2 limit=100 total_need=30
  in pile[0] valid=1 offline=0 need=50 rated=200 min=1
  in pile[1] valid=1 offline=0 need=-20 rated=200 min=1
  status=0
  out pile[0] ratio=1.66666667 power=166.667 assigned=166.667
  out pile[1] ratio=0 power=0 assigned=1
A8 property cases=10000 failing_cases=0 failures=0
```

## Hand calculations

A1 (AVG no_weight), one online pile real=0, need=10, min=5, rated=10,
limit=100: weight = 0 because real_power == 0, so total_weight = 0. AVG
writes assigned 0 and remaining = max(100 - 0, 0) = 100. Base must not run;
if it did, min fill would raise the pile to 5 and need fill to 10. Expected
assigned 0, remaining 100, idle 0, no_weight true. v3's NaN path leaves 0.

A2 (FOLLOW_NEED raw total): total_need = 50 + (-20) = 30. A: need 50 > 0,
limit 100 > 0, total 30 > 0; ratio 50/30, power 100 * 50/30 = 166.6667;
rated 200 is above it and min 1 is below it, so A = 166.6667. B: need -20
fails `need > 0`, so the idle branch gives min 1. Assigned sum 167.6667 >
limit, so plan remaining clamps to 0.

A3 (AVG negative need clamp record), A need=100, B need=-40, both rated=200,
min=1, real=10, times 10 and 10, limit=60. Clamped needs are 100 and 0.
charging_count 2; total_need 100; avg_demand 50; avg_rated 200; all_time 20;
start 0.5. Weight A = 1 + 2*(100/50) + 0.8*(200/200) + 1.5*0.5 +
2.5*min(1, 100/200) = 1 + 4 + 0.8 + 0.75 + 1.25 = 7.8. Weight B = 1 + 0 +
0.8 + 0.75 + 0 = 2.55. Total weight 10.35. A share = 60 * 7.8/10.35 =
45.2173913043 (AVG order key A then B, so base visits A first). Base min
fill: available 60 - 45.217391 = 14.782609 >= 1, so B becomes 1. Need fill:
budget 13.782609 < A's gap 54.782609, so A stays. remaining =
60 - 45.217391 - 1 = 13.782609. Expected [45.217391, 1], no_weight false.

v3 difference for A3: v3 uses the raw -40 in total_need (60), avg_demand
(30), the demand terms (A 6.6667, B -2.6667), B's utilization (-0.2, weight
term -0.5), total_weight, the sorted base order and base's need fill. The
clamp does more than zero a demand term, which is why the header lists those
consequences.

## Mutations (A6)

Each mutation was applied to the green tree, rebuilt, run, and restored.
Logs: `/tmp/p5-03c-ev-fix2-verify/mutation-*.log`.

| # | Mutation | File | Expected red | Observed (rc=8) |
|---|----------|------|--------------|-----------------|
| a | `if (false && no_weight)`: base runs on no_weight | `iems_ev_alloc_plan.c` | A9 | A9 actual 5; also A6b no_weight false and A7 property |
| b | FOLLOW_NEED mapping clamps need again | `iems_ev_alloc_plan.c` | A10 | A10 actual 100 |
| c | total_need adds clamped need | `iems_ev_alloc_follow_need.c` | module A9, plan A10 | both actual 100 |
| d | `pile_valid` rejects negative need | `iems_ev_alloc_follow_need.c` | module A9 | status 1 BAD_CONFIG; also plan A10 and A8b FOLLOW_NEED |

After the last restore, the rebuild and focused ctest are green again
(`final-ctest.log`).

## Guards

All six scripts returned 0 after the green build:

| Script | rc |
|--------|----|
| check_no_dynamic_memory.py | 0 |
| check_stack_usage.py | 0 |
| check_alloc_null.py | 0 |
| check_component_boundary.py | 0 |
| check_plane_isolation.py | 0 |
| check_open_closed_plugins.py (OCP) | 0 |

## Deviations and notes

- AVG keeps its `need = max(need, 0)` clamp for FCFS/AVG/base. This is a
  recorded deviation from v3's raw-negative AVG terms; the header now lists
  the total_need/avg_demand, demand-term, utilization-weight, base-order and
  base-need-fill consequences, and A11 pins one vector.
- FOLLOW_NEED now accepts a finite negative need. `iems_ev_alloc_follow_need`
  sums raw values and no longer rejects a negative need. `iems_ev_alloc_avg`
  keeps its own negative-need rejection, so the plan clamps before calling it.
- BESS `enable=false` clears the caller state including mode/pending, while
  v3's mode/pending are function statics that survive the memset. Recorded in
  `iems_bess_expansion_state.h`; behavior unchanged.
- The old coordinator entries keep `grid.s_kva = 0`
  (`iems_microgrid_coordinator.c:165`); groups with an EV slot must use
  `evaluate_cycle_periods_port` and fill `grid_s_kva`. Recorded in
  `iems_microgrid_coordinator.h`; behavior unchanged.
- No full ctest, no ASAN, no gates, no push, no merge, no test-platform
  changes.
