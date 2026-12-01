# P5-03c EV sample filters verify: ring extrema and 10-sample stability

Goal: `iems_sample_filter` moves v3 `p1_filter`
(`src/ems/strategy/strategy_period_ctrl.c:541-661`) into a pure module with a
caller-owned ring, and `iems_power_stable` moves v3
`check_power_is_stable` (`src/ems/strategy/strategy_chargingpile.c:295-323`)
into a pure module with a caller-owned 10-sample window. Both supply the EV
phase's missing `max_grid_kw` and `grid_power_stable` inputs without tag reads,
timers, allocation, globals or stack arrays.

Baseline `integration-night-2026-11-27` tip `41dd85b7`.
Worktree `/tmp/iems-p5-03c-ev-filters/wt`, branch
`worktree-P5-03c-ev-filters`. Not pushed, not merged.

## Commits

- Red: `610bbfa0`. Header contracts, BAD_CONFIG/false stubs, 10 acceptance
  cases and both CMake entries. Red run rc=8.
- Green: `4a8f859c`. Both implementations, clang-format applied, 10/10 green.
- Evidence: this file

Production files: `cmd/iems/iems_sample_filter.h` (contract),
`cmd/iems/iems_sample_filter.c`, `cmd/iems/iems_power_stable.h`,
`cmd/iems/iems_power_stable.c`, `tests/test_iems_sample_filter.c` (A1-A4, A7),
`tests/test_iems_power_stable.c` (A5-A7), plus two lines in
`cmd/iems/CMakeLists.txt` and two 3-line blocks in `tests/CMakeLists.txt`. No
other module changed. The tracked root `verify.md` belongs to the P5-03b c6
slice and was not touched. This slice follows the
`verify-p5-03b-c7-ev.md` / `verify-p5-03c-ev-hub-piles.md` precedent and keeps
its evidence in its own file.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 data shape, `iems_sample_filter_t`, status enum, `IEMS_FILTER_MAX_SAMPLES` | `cmd/iems/iems_sample_filter.h:42-51` |
| 1 data shape, `iems_power_stable_t` with `values[10]` | `cmd/iems/iems_power_stable.h:36-41` |
| 2 append no-op on NULL/zero cap, write, wrap, full | `cmd/iems/iems_sample_filter.c:10-16` |
| 3 BAD_CONFIG list, unfilled clamp, empty window, out untouched | `cmd/iems/iems_sample_filter.c:18-31` |
| 3 v3 two-segment traversal, start formula | `cmd/iems/iems_sample_filter.c:33-59` |
| 4 invalid step returns false, window unchanged | `cmd/iems/iems_power_stable.c:14-17` |
| 4 evict/update/count/index order, avg, two-pass variance | `cmd/iems/iems_power_stable.c:19-35` |
| 4 strict `variance < threshold^2` | `cmd/iems/iems_power_stable.c:35` |
| 5 pure, no IO/clock/global/allocation/stack array | both `.c` files |

Contract points written into the headers: append/wrap/unfilled window
semantics and BAD_CONFIG not writing `*out` (`iems_sample_filter.h:10-29`).
The stable header pins the fixed 10 samples, the kW threshold with kW^2
variance, the strict less-than and the invalid-step no-change
(`iems_power_stable.h:9-23`).

Deviations from v3, both required by the ticket:
- an empty window (fresh filter, `!full && pos == 0`) is BAD_CONFIG, where v3
  reads unwritten `data[0]`.
- non-finite values are stored as given and not filtered by append or extrema,
  matching v3's unconditional write.
- a non-finite or non-positive threshold is an invalid step that returns false
  without changing the window, where v3 would compare against 0 or a negative
  square.

## Hand calculations (independent of the implementation)

A3 wraparound. cap 4, append 1,2,3,4,5. The fifth write lands at index 0, so
pos=1, full=true, values=[5,2,3,4]. last_n=3: pos < 3, so start =
cap - (3 - pos) = 4 - 2 = 2. Scan [2,3] = 3,4, then [0,0] = 5, window
[3,4,5], max 5, min 3. last_n=4: start = 4 - (4 - 1) = 1, scan [1,3] =
2,3,4 then [0,0] = 5, window [2,3,4,5], max 5, min 2. last_n=1: pos >= 1,
start = 0, window [5]. last_n=2: start = 4 - (2 - 1) = 3, window [4,5].

A5 variance exactly 9. Five 0s then five 6s: sum 30, mean 3. Each deviation is
-3 or +3, each square 9, variance 90 / 10 = 9. The verdict is
9 < 3^2 = 9, false. With threshold 3.1: 9 < 9.61, true. Ten identical 7s give
variance 0, true. Alternating 0,10: mean 5, deviations +-5, variance 25, and
25 < 9 is false from the second sample on.

A5 eviction. Ten 100s then 0. The window becomes nine 100s and one 0, sum 900,
mean 90. Sum of squares = 9 * 10^2 + 90^2 = 900 + 8100 = 9000, variance
9000 / 10 = 900. With threshold 31: 900 < 961, true. If the evicted 100 stays
in the sum, sum is 1000, mean 100, variance = (9 * 0 + 100^2) / 10 = 1000,
and 1000 < 961 is false.

A6 partial window. 0,0,6: mean 2, squares 4 + 4 + 16 = 24, variance 8, and
8 < 9 true. Then 0: mean 1.5, squares 2.25 + 2.25 + 20.25 + 2.25 = 27,
variance 6.75, and 6.75 < 9 true. While not full the window is
values[0..count-1] in write order, asserted directly.

## Commands and raw results

All commands from `/tmp/iems-p5-03c-ev-filters/wt`. Logs are in
`/tmp/p5-03c-ev-filters-verify/`.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
# rc=0 (configure.log)
cmake --build build --target test_iems_sample_filter test_iems_power_stable -j"$(nproc)"
# red stub: rc=0, only one pre-existing open62541 third-party warning (build-red.log)
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_sample_filter|test_iems_power_stable' --output-on-failure
```

Red run (`red.log`), rc=8:

```
1/2 Test #170: test_iems_sample_filter ..........***Failed    0.49 sec
 4 FAILED TEST(S)
2/2 Test #171: test_iems_power_stable ...........***Failed    0.62 sec
 5 FAILED TEST(S)
0% tests passed, 2 tests failed out of 2
```

The stub returns BAD_CONFIG/false, so the positive cases fail. A4 (negative
cases only) and part of the invalid-step case pass trivially under the stub.
The first green run exposed a defect in the A4 test itself, not in the module:
the append no-op check compared the buffer against an all-sentinel snapshot
while the buffer already held the two appended samples. The green commit
corrects that snapshot to copy the current buffer. No expected extremum,
status or variance was changed at any point.

Green run after the implementation (`green-final.log`), rc=0:

```
1/2 Test #170: test_iems_sample_filter ..........   Passed    0.02 sec
2/2 Test #171: test_iems_power_stable ...........   Passed    0.01 sec
100% tests passed, 0 tests failed out of 2
```

Direct binary run (`green-verbose-sample.log`, `green-verbose-stable.log`),
both rc=0:

```
[==========] tests: Running 5 test(s).
A7 property cases=10000 failing_cases=0 failures=0
[==========] tests: 5 test(s) run.
[  PASSED  ] 5 test(s).
```

Test count: 5 cases for the ring (A1, A2, A3, A4, A7) and 5 for the window
(A5 identical/alternating, A5 boundary/eviction, A5 invalid, A6 partial, A7),
10 total, with 10,000 property cases each.

## Guards (ticket A9)

All six rc=0 (`guard-*.log`), after the green build:

| guard | rc | tail |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |

## Mutations (ticket A8)

Every mutation was applied to the committed implementation, rebuilt, run, and
reverted with `git checkout --`. The final rebuild and run are green again
(`build-final.log`, `green-final.log`, rc=0). Logs are
`/tmp/p5-03c-ev-filters-verify/mutation-<id>.log`.

| id | mutation | expected red case | observed |
| --- | --- | --- | --- |
| a | delete the `[0, pos)` second segment of the wraparound scan | A3 (last_n=3 max 5) | `MISMATCH max actual=4 expected=5`. A3 and A7 failed. A7 failing_cases=6815. ctest rc=8 |
| b | drop the unfilled clamp `n = pos` | A2 (two samples use 2, not 5) | `MISMATCH max actual=12345 expected=3` (unwritten sentinel read). A2 and A7 failed. A7 failing_cases=10000. ctest rc=8 |
| c | stability verdict `variance <= threshold^2` | A5 (variance exactly 9) | `A5 exact9 tenth count=10 ... variance=9 threshold=3` returned stable=1, assert_false failed. A5 boundary and A7 failed. ctest rc=8 |
| d | keep the evicted sample in the window sum | A5 (ten 100s then 0) | `A5 evict 0 count=10 sum=1000 avg=100 variance=1000 threshold=31` returned stable=0, expected true. A5 boundary and A7 failed. A7 failures=299972. ctest rc=8 |

## Residuals

- No production caller is wired to either module. That is out of scope by the
  ticket non-goals. The EV phase still fills 0/false until a follow-up slice
  supplies `max_grid_kw` and `grid_power_stable`.
- `cap` above `IEMS_FILTER_MAX_SAMPLES` is not rejected, because the storage is
  caller-owned and the ticket rejects only `cap == 0`. The 1200 limit is
  documented in the header as the intended v3 20-minute bound.
- Property tests sample thresholds and values on a quarter grid, so they
  compare the verdict against an independent two-pass variance. Exact-boundary
  behavior is pinned by the hand-computed A5 cases.
- Per the ticket, no full ctest, ASAN, formal run or v3 trace comparison was
  run, and nothing was pushed.
