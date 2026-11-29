# P5-03b c21 verify: one 31-slot EV pile capacity

Goal. v3 covers 31 EV charging-pile slots; EdgeC's 30 was a migration cap, not
a product choice. All seven EV modules now alias one shared
`IEMS_EV_MAX_PILES` (31). Arrays, loops and boundary checks follow it: 31 piles
allocate and 32 is rejected with zero writes. The 30-pile vectors keep their
results. No EV sampling/IO/producer, tag/DataHub slot or hub grouping change.

Baseline `2506fcdd` (`integration-night-2026-11-27`). Worktree
`/tmp/iems-p5-03b-c21-pile-31/wt`, branch `worktree-P5-03b-c21-pile-31`.
Not pushed, not merged. `/tmp/iems-integration/wt`, `/home/edge/EdgeC` and
`/home/edge/test-platform` untouched.

## Commits

- Red `38db9aa1`: the 31-pile acceptance cases and the 32-rejection boundary in
  the seven focused suites plus the two hub suites; headers still cap at 30.
- Green `78337fa7`: `cmd/iems/iems_ev_limits.h` with `IEMS_EV_MAX_PILES 31`,
  the seven aliases, comment/capacity updates, and the run property oracle fix
  described below.
- Evidence: this file.

## Design placement

| concern | owner | why |
| --- | --- | --- |
| capacity value | `cmd/iems/iems_ev_limits.h` | one literal; a capacity change is one edit |
| module names | seven `IEMS_EV_*_MAX_PILES` macros | aliases keep existing callers and tests readable |
| arrays, loops, range checks | the aliases | each module's code is unchanged; only the value moves |
| run oracle | `tests/test_iems_ev_run.c` | clears unread plan fields before the independent plan stage |

`grep -rn MAX_PILES cmd/iems/` now shows one literal (`iems_ev_limits.h:14`)
and seven `#define IEMS_EV_*_MAX_PILES IEMS_EV_MAX_PILES` aliases. No module
has an independent 30.

## Spec to implementation

| spec | code |
| --- | --- |
| one shared `IEMS_EV_MAX_PILES` = 31 | `cmd/iems/iems_ev_limits.h:14` |
| FCFS cap and 31-entry order array | `cmd/iems/iems_ev_alloc_fcfs.h:51`, `.c:40,64` |
| FOLLOW_NEED cap | `cmd/iems/iems_ev_alloc_follow_need.h:58` |
| AVG cap and zeroing bound | `cmd/iems/iems_ev_alloc_avg.h:86`, `.c:33,51` |
| base cap and 31-entry order array | `cmd/iems/iems_ev_alloc_base.h:81`, `.c:54,73` |
| plan cap and 31-entry mapping arrays | `cmd/iems/iems_ev_alloc_plan.h:95`, `.c:38,75,102,126,165` |
| setpoints cap and clearing bound | `cmd/iems/iems_ev_setpoints.h:49`, `.c:20,31` |
| run cap and 31-entry mapping arrays | `cmd/iems/iems_ev_run.h:106`, `.c:18,68,155,173` |
| hub assembly/step follow the run cap | `cmd/iems/iems_ev_hub_piles.c:92,101`, `iems_ev_hub_step.c:14,44` |
| 31 accepted / 32 rejected / zero writes | focused cases A10/A7/A6/A6c below |

## Independent hand derivations

FCFS A10. 31 online piles, need 1, rated 10, min 0, times 0..30, limit 31,
offline 0. Descending time visits pile 30 first; each takes min(1, remaining)
= 1, so assigned is 1 for every pile and remain = 31 - 31 = 0.

FOLLOW_NEED A7 count=31. total_need = 31 * 1 = 31, limit 31. ratio = 1/31,
power = 31 * 1/31 = 1, which is neither above rated 10 nor below min 0, so
every pile is 1.

AVG A6 count=31. Identical piles, need 1, rated 10, min 0, real 1, time 10/0:
charging_count 31, total_need 31, avg_demand 1, avg_rated 10, all_time 310,
start 1/31, util 0.1. weight = 1 + 2*(1/1) + 0.8*(10/10) + 1.5*(1/31) +
2.5*0.1 = 4.098387096774194 = 4.05 + 1.5/31. total_weight = 31*weight, share
= 100*(1/31) = 3.2258 > need, so each assigned 1 and remaining = 100 - 31 =
69, no_weight false.

Base A7 count=31. 30 online piles with need 0, assigned 0, real 1, plus pile
30 with need 5, assigned 5, real 0; limit 10, offline 0. available = 10 - 5 =
5, no min fill (min 0), no need fill (assigned == need). total2 = 5, idle = 5.
Pile 30 is the only idle pile and min 0 means idle > min is false, so its
assigned becomes 0; idle_count 1; remaining = 10 - 0 = 10.

Plan A6c. FCFS and FOLLOW_NEED with need 1 and limit 31 assign 1 each and leave
remaining 0. AVG with need 1, limit 100 and the A6 weight above assigns 1 each
and leaves remaining 69.

Setpoints A6c. 31 valid online piles, control on, assigned i, rated 100:
every write is true and value is i, including value 30 at index 30.

Run A6c. The same FCFS vector through plan plus setpoints: assigned 1, write
true, value 1, remaining 0, idle 0, no_weight false for all 31.

## Commands and raw results

All commands from `/tmp/iems-p5-03b-c21-pile-31/wt`; logs in `/tmp/p5-03b-c21-*`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0
cmake --build build --target test_iems_ev_alloc_fcfs test_iems_ev_alloc_follow_need \
  test_iems_ev_alloc_avg test_iems_ev_alloc_base test_iems_ev_alloc_plan \
  test_iems_ev_setpoints test_iems_ev_run test_iems_ev_hub_piles test_iems_ev_hub_step \
  -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_ev_(alloc_fcfs|alloc_follow_need|alloc_avg|alloc_base|alloc_plan|setpoints|run|hub_piles|hub_step)$' \
  --output-on-failure
```

Red run (`red2.log`), rc=8. Eight of nine suites failed, each at exactly its
31-pile case; `hub_step` stayed green because its over-cap argument moves with
`MAX+1`:

| suite | failed case |
| --- | --- |
| alloc_fcfs | `test_a10_max_piles_accepts_31` |
| alloc_follow_need | `test_a7_legal_edges` |
| alloc_avg | `test_a6_legal_edges` |
| alloc_base | `test_a7_bounds_and_last_pile` |
| alloc_plan | `test_a6c_max_piles_accepts_31` |
| setpoints | `test_a6c_max_piles_accepts_31` |
| run | `test_a6c_max_piles_accepts_31` |
| hub_piles | `test_a7_legal_edges` |

Typical red line: `A10 MAX=30 count=31` then `ERROR: 1 != 0` at the status
assertion; the modules returned BAD_CONFIG for count 31.

Green run (`green2.log`), rc=0:

```
100% tests passed, 0 tests failed out of 9
```

Count lines from the binaries (`counts.log`):

```
A10 MAX=31 count=31
A7 MAX=31 count=31 is legal; total_need 31, limit 31 -> each 1
A6 MAX=31 count=31 is legal
A7 MAX=31 count=31
A6c MAX=31 count=31          (plan, setpoints, run)
A7 MAX=31 count=31 is legal  (hub_piles)
A9/A8/A7/A6 property cases=10000 failing_cases=0 failures=0
```

ASAN (`build-asan`, Debug plus `-fsanitize=address -fno-omit-frame-pointer`):
all nine focused suites pass, rc=0, zero AddressSanitizer reports
(`asan-all.log`). This also covers the 32-rejection zero-write paths.

## One-source check

```sh
grep -rn 'MAX_PILES' cmd/iems/ | grep '#define'
```

```
cmd/iems/iems_ev_limits.h:14:#define IEMS_EV_MAX_PILES 31
cmd/iems/iems_ev_alloc_fcfs.h:51:#define IEMS_EV_ALLOC_MAX_PILES IEMS_EV_MAX_PILES
cmd/iems/iems_ev_alloc_follow_need.h:58:#define IEMS_EV_NEED_MAX_PILES IEMS_EV_MAX_PILES
cmd/iems/iems_ev_alloc_avg.h:86:#define IEMS_EV_AVG_MAX_PILES IEMS_EV_MAX_PILES
cmd/iems/iems_ev_alloc_base.h:81:#define IEMS_EV_BASE_MAX_PILES IEMS_EV_MAX_PILES
cmd/iems/iems_ev_alloc_plan.h:95:#define IEMS_EV_PLAN_MAX_PILES IEMS_EV_MAX_PILES
cmd/iems/iems_ev_setpoints.h:49:#define IEMS_EV_SETPOINTS_MAX_PILES IEMS_EV_MAX_PILES
cmd/iems/iems_ev_run.h:106:#define IEMS_EV_RUN_MAX_PILES IEMS_EV_MAX_PILES
```

## Guards

All from the committed green tree. Six guards plus SRP, each rc=0:

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_single_responsibility.py | 0 | All files and functions respect Single Responsibility bounds. |

`check_component_budgets.py --root .` was not usable in a focused build: it
expects full archives such as `build/adapters/mcp_industry/libedge_mcp_industry.a`,
which the focused targets do not produce. The merged-branch battery owns it.

## Mutations

Each mutation was applied to the green tree, the focused target rebuilt, run,
and reverted with `git checkout --`. Logs are `/tmp/p5-03b-c21-mut-*.log`.

| id | mutation | expected red | observed |
| --- | --- | --- | --- |
| a | `IEMS_EV_AVG_MAX_PILES` back to literal 30 | one-source grep and AVG 31 acceptance | grep shows `#define IEMS_EV_AVG_MAX_PILES 30`; `A6 MAX=30 count=31 is legal` then `test_a6_legal_edges` failed; rc=1 |
| b | FCFS `count > MAX` becomes `count >= MAX` | 31 acceptance | `A10 MAX=31 count=31` then `1 != 0`; `test_a10_max_piles_accepts_31` and `test_a9_property_10k` failed; the 32-rejection case stays green because 32 is still `>=`-rejected; rc=2 |
| c | FCFS `size_t order[MAX]` becomes `order[30]` with MAX 31 | A1 out-of-bounds red | non-ASAN focused run stayed green (overflow landed in padding); the same mutated source under ASAN aborted in `test_a10_max_piles_accepts_31` with `stack-buffer-overflow` at `iems_ev_alloc_fcfs.c:65` (`order[i] = i`). Unmutated ASAN run is green, 10/10 |

Mutation b note: the `>=` mutation makes the acceptance boundary fail first;
it cannot make the separate 32-rejection case fail because 32 remains above
both `>` and `>=`.

## Residuals

- Only the nine focused suites ran. Full ctest, ASAN/UBSAN/TSAN matrix, arch
  gates and fanalyzer are the merged-branch battery.
- The v3 31-slot fact comes from the slice and handover §5.2 item 5; no live
  v3 trajectory comparison was run.
- `docs/design/strategy-classification.tsv` still says the `ev_allocation`
  row has at most 30 piles / 120 points per cycle. The classification result
  is unchanged at 31 (124 > 100), and that design doc is outside this slice;
  it is left as a doc-truth follow-up.
- `check_stack_usage.py` scans source arrays with literal bounds; the EV
  module arrays use the macro, so the guard rc=0 does not measure their frames.
  No `-fstack-usage` artifact was produced. This is unchanged from the 30-pile
  code.
- The run property oracle was latent-wrong at base: it fed raw offline plan
  fields into AVG while the run contract clears them. The base 30-pile RNG
  stream happened to sample no AVG case with an offline charge time; the
  31-pile stream does. The green commit fixes the oracle to the documented read
  path. This is a test fix, not an implementation change.
- EV sampling/IO/producer, tag/DataHub slots and hub grouping are untouched,
  per the slice non-goals.
