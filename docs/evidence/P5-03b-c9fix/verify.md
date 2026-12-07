# P5-03b c9/c10 review-fix verify: owner order, PF bounds, stub reasons

Unit goal: close the seven findings of the final adversarial review of the
P5-03b c9/c10 slices, plus the follow-up decision to remove the always-true
`p_adopted` field. The findings were: the host owner guard ran after the
storage memset (a real defect); the stub app's reason table missed the three
new decision reasons; the host accepted non-finite PF deadband/p_min and an
unbounded PF `unit_count`; the BESS power `now_s` and `delay_cnt` docs were
wrong; the PF decision header still said pf_deadband was unused; and the
BESS power evidence file was overwritten by the c9 merge.

Baseline `integration-night-2026-11-27` tip `e08cb13a`. Worktree
`/tmp/iems-p5-03b-c9fix/wt`, branch `worktree-P5-03b-c9fix`. Not pushed, not
merged, `/home/edge/test-platform` untouched.

## Commits

- Red `bc72f38b`: host A6/A7/A8, the stub over-compensated vector, and the
  `p_adopted` assertion removal. 3 of 8 host cases and the stub golden case
  fail on this tree.
- Green `8c8efce8`: owner guard before the memset, PF deadband/p_min finiteness
  and `unit_count` bound, the three stub reason names, `p_adopted` removed,
  and the BESS/PF header docs.
- Evidence: this file and the restored `verify-p5-03c-bess-power.md`.

## Changed files

Production and fixture, 40 insertions / 21 deletions on top of the red tests:

- `cmd/iems/iems_strategy_host.c` (owner order, PF validation, unit bound,
  `p_adopted` assignment removed)
- `cmd/iems/iems_strategy_host.h` (codes, step contract, group-result residual,
  `p_adopted` field removed)
- `tests/fixtures/ems_reactive_stub_app.c` (three reason names)
- `cmd/iems/iems_bess_expansion_power.h` (now_s epoch, delay_cnt, field note)
- `cmd/iems/iems_pf_decision.h` (pf_deadband use, field note)

Red tests: `tests/test_iems_strategy_host.c` (+A6-A8), and the new vector in
`tests/test_iems_reactive_stub_app.c`.

## Commands and raw output

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_strategy_host test_iems_reactive_stub_app test_iems_pf_decision test_iems_bess_expansion_power -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_strategy_host|test_iems_reactive_stub_app|test_iems_pf_decision|test_iems_bess_expansion_power' \
  --output-on-failure
EDGEC_REACTIVE_STUB_APP=$PWD/build/tests/ems_reactive_stub_app \
  LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_reactive_stub_app
```

Configure rc 0 (`configure.log`). Baseline focused ctest rc 0, 4/4
(`baseline-ctest.log`). Red build rc 0 (`red-committed-build.log`), red ctest
rc 8 (`red-committed-ctest.log`):

```
1/2 Test  #84: test_iems_reactive_stub_app ......***Failed   47.81 sec
[  ERROR   ] --- (nil) == (nil)
[   LINE   ] --- .../tests/test_iems_reactive_stub_app.c:701: error: Failure!
[  FAILED  ] test_pf_golden_and_state_sequence
...
[ RUN      ] test_a6_same_storage_owner_reject
[  ERROR   ] --- -1 != 0
[   LINE   ] --- .../tests/test_iems_strategy_host.c:612: error: Failure!
[  FAILED  ] test_a6_same_storage_owner_reject
[ RUN      ] test_a7_pf_create_guards
A2 create reject code=pf_deadband err=(null)
[  ERROR   ] --- 0x7fff506a5a00 != (nil)
[   LINE   ] --- .../tests/test_iems_strategy_host.c:275: error: Failure!
[  FAILED  ] test_a7_pf_create_guards
[ RUN      ] test_a8_pf_unit_count_bound
[  ERROR   ] --- 0 != -1
[   LINE   ] --- .../tests/test_iems_strategy_host.c:694: error: Failure!
[  FAILED  ] test_a8_pf_unit_count_bound
================
 3 FAILED TEST(S)
0% tests passed, 2 tests failed out of 2
```

Green build rc 0 (`final-green-build.log`), green ctest rc 0
(`final-green-ctest.log`):

```
1/4 Test  #84: test_iems_reactive_stub_app ......   Passed   47.88 sec
2/4 Test #142: test_iems_pf_decision ............   Passed    0.00 sec
3/4 Test #173: test_iems_strategy_host ..........   Passed    0.00 sec
4/4 Test #177: test_iems_bess_expansion_power ...   Passed    0.00 sec

100% tests passed, 0 tests failed out of 4
```

Direct runs: host 8/8 (`green-host-direct.log`), stub 6/6
(`green-stub-direct.log`), pf_decision 20/20, bess_expansion_power 14/14. The
host A6 line is `A6 same-storage reject t=3000 P=-10.000000 Q=0.000000 ...
group=0`.

## Independent expectations

The over-compensated vector comes from the ticket formula and v3
`strategy_pf_ctrl.c:167-204,660-687`, not from a run of the app:

- `qt = |P| * tan(acos(0.95)) = 100 * 0.328684105 = 32.8684105`
- `q_tol = min(0.5 * qt, 0.30) = 0.30`
- `q_edge = qt - q_tol = 32.56841051788632`
- `Q = 10` is in band because `|10| <= qt`.
- `|pf| 0.99 > |0.95| + 0.02 = 0.97` strictly, so the STANDBY tick is
  over-compensated and enters RUNNING, skipping the start delay.
- `q_target = clip(10, +/-q_edge) = 10.0`; the app logs it with `%.3f` as
  `q_target=10.000`, state 2, reason `OVER_COMPENSATED`.

The vector enters RUNNING, so the following waiting vector cannot start its
start delay from STANDBY. The test re-seeds the in-band non-over-compensated
hold (`Q=27`, `pf=0.9654`); RUNNING then goes STANDBY holding the
over-compensated 10.0 command, and the waiting vector publishes
`state=1 q_target=10.000 reason=WAITING_START` before its RUNNING transition.
That is the only change to the existing sequence; the earlier hold assertion
still sees 32.568.

Host A6: after the t=1000 step the live host owns `storage`; a second create
on the same storage must return NULL/"owner" without touching the host, so the
t=3000 step still sees the coordinator slot (P=-10) and the PF slot (Q=0 at
the second core beat). A7: NaN deadband and +Inf p_min return
"pf_deadband"/"pf_p_min" with the storage zeroed. A8: `pf_unit_count = 65`
returns -1 with `out` untouched and the coordinator byte-identical.

## p_adopted removal

`rg -n p_adopted --glob '!build/**'` finds no reference after the green
commit. The field, the step assignment, the test assertions, the `print_out`
argument and the header paragraph are gone; A5 still asserts `group_result`
and its equality with `coord.last_group_result`. The decision rationale came
from the coordinator (v3 keeps planning at power 0 with no plan, so economic
OK+P=0 is correct; the host's group path always returned OK, making
`p_adopted` always true and misleading).

## Mutations

Each mutation was applied to the green commit, rebuilt, run, then restored
with `git checkout -- <file>`. All mutated runs are red for their intended
case only; the restore run is green (`restore-ctest.log`, rc 0, 4/4).

| # | Mutation | Red case | Output | Log |
| --- | --- | --- | --- | --- |
| M1 | `memset` before the owner guard | A6 only | `-1 != 0` at the t=3000 step | `mutation-M1.log` |
| M2 | drop `OVER_COMPENSATED` from `k_reasons` | stub golden only | `assert_non_null(strstr(...OVER_COMPENSATED))` at line 701 | `mutation-M2.log` |
| M3 | drop the PF deadband/p_min finite checks | A7 only | create returned a host instead of NULL | `mutation-M3.log` |
| M4 | drop the `pf_unit_count` bound | A8 only | `0 != -1` | `mutation-M4.log` |

M1-M4 builds rc 0; each mutated test rc 1 and reported only the red case
listed. M2 needed the stub app fixture rebuild; its 47 s run is the only slow
mutation.

## Guards

All six acceptance guards, run from the worktree root after the restore:

| Guard | rc | First line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `[ZERO_DYNAMIC_MEMORY_GUARD] No new violations. ...` |
| `check_stack_usage.py --root .` | 0 | `[STACK_USAGE_GUARD] No new violations. ...` |
| `check_alloc_null.py --root .` | 0 | `[ALLOC_NULL_GUARD] No violations.` |
| `check_component_boundary.py --root .` | 0 | `[COMPONENT_BOUNDARY_GUARD] clean. ...` |
| `check_plane_isolation.py --root .` | 0 | `[PLANE_ISOLATION_GUARD] No new violations. ...` |
| `check_open_closed_plugins.py --root .` | 0 | `[OCP_PLUGIN_GUARD] No new violations. ...` |

Logs: `/tmp/p5-03b-c9fix-verify/guard-*.log`. Because the host output struct
lost a field, `check_public_structs.py`, `check_caller_allocated_storage.py`
and `check_composition_root.py` were also run: rc 0 each.

`clang-format --dry-run --Werror` is clean on `iems_strategy_host.{c,h}` and
`test_iems_strategy_host.c`. The stub test file, the two headers and the stub
fixture already carried violations at the baseline
(`test_iems_reactive_stub_app.c` lines 89-90, 594-595, 696, 725, ...;
`iems_bess_expansion_power.h:113-114` signature wrap;
`iems_pf_decision.h:209` comment; fixture tag comments and reason-table
alignment). No line added by this change is flagged.

## Item 7

`git show 50e29907:verify.md > verify-p5-03c-bess-power.md` restores the
254-line BESS power evidence verbatim (committed with this file).

## Residuals

- PF slot failures are still invisible to the consumer: the group records
  only the P channel, so `last_group_result` and `group_result` do not show a
  PF BAD_CONFIG or core failure; it currently surfaces only as the PF slot
  not committing Q. Documented in `iems_strategy_host.h`; fixing it needs the
  group/economic adapter and is out of scope.
- Full ctest, ASAN/UBSAN, the build-warning gate and v3 trajectory comparison
  did not run, per the ticket. Only the four focused tests ran.
- BESS power behavior is unchanged; items 4 and 5 are documentation only.
- PF decision behavior is unchanged; item 6 is comment-only.
- Item 2's re-hold (one extra PCC seed) is a test-only consequence of the
  over-compensated vector entering RUNNING; the production sequence is
  unchanged.
- `expect_create_failure` now destroys a host that a buggy tree creates, so a
  red A7 cannot leave the process singleton set for A8. Under the green tree
  it never triggers.
