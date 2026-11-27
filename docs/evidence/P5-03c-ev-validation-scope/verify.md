# P5-03c EV validation-scope verify: run validates only what it reads

Goal: `iems_ev_alloc_run` validates the fields its read path actually touches.
An invalid pile validates nothing, a valid offline pile validates only
`offline_power_kw`, and a valid online pile validates `rated_kw` plus (control
on) `need_kw` / `min_kw` / `real_power_kw` / charge times. Unread fields are
cleared before the plan and setpoint sub-calls, whose strict all-pile contracts
do not change. A comm-failed offline pile with NaN rated no longer fails the
tick or blocks the online pile writes.

Baseline `integration-night-2026-11-27` tip `6579e744` (P5-03c-ev-parity
merged). Worktree `/tmp/iems-p5-03c-ev-valid/wt`, branch
`worktree-P5-03c-ev-valid`. Not pushed, not merged.

## Commits

- Red: `974b7a03` (tests only: 5 failures with the old all-pile validator)
- Green: `5ca85bf6` (`cmd/iems/iems_ev_run.c` and `.h`; 16/16 green)
- Evidence: this file

Production files: `cmd/iems/iems_ev_run.c` (class validator, two mappers),
`cmd/iems/iems_ev_run.h` (contract). Tests: `tests/test_iems_ev_run.c`. No
other module changed (`git show --stat 5ca85bf6`: 2 files, +95/-32; red commit:
1 file). The tracked root `verify.md` belongs to the P5-03b c8 slice and was
not touched; this file follows the `verify-p5-03c-ev-hub-piles.md` precedent.

## Spec to implementation

| ticket rule | code |
| --- | --- |
| 1 `!valid` validates nothing | `run_valid` skips before any field check, `iems_ev_run.c:73` |
| 1 `valid && offline` validates only `offline_power_kw` | `pile_offline_valid`, `iems_ev_run.c:58-60` |
| 1 `valid && !offline` rated; control on plan fields | `pile_online_valid` + `pile_plan_fields_valid`, `iems_ev_run.c:45-60` |
| 1 control off reads only rated / offline_power | `run_without_control`, unchanged read set, `iems_ev_run.c:93-117` |
| 1 negative need allowed, negative limit clamped | unchanged from parity, `iems_ev_run.c:70-80,164` |
| 2 invalid maps to all zero, `valid = false` | `map_plan_pile` / `map_setpoint_pile` zero-init and early return |
| 2 valid offline: plan fields zero, offline_power kept | `map_plan_pile` early return; `map_setpoint_pile` copies only offline_power |
| 2 valid online: plan fields kept, offline_power cleared | `map_plan_pile` full copy; `map_setpoint_pile` never copies offline_power |
| 2 plan/setpoint direct contracts unchanged | no edit to `iems_ev_alloc_plan.*` / `iems_ev_setpoints.*` |
| 4 header: read-path alignment, fail-closed deviation | `iems_ev_run.h:18-40,82-85` |
| 5 pure | no IO/clock/global/allocation added |

## Commands and raw output

Build and focused test (run from the worktree):

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build --target test_iems_ev_run -j"$(nproc)"
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R 'test_iems_ev_run' --output-on-failure
```

Red (commit `974b7a03`, old validator; `/tmp/p5-03c-ev-valid-verify/red.log`,
test binary rc 5):

```
[==========] tests: 16 test(s) run.
[  PASSED  ] 11 test(s).
[  FAILED  ] tests: 5 test(s), listed below:
[  FAILED  ] test_scope_a1_offline_nan_rated
[  FAILED  ] test_scope_a2_invalid_garbage
[  FAILED  ] test_scope_a4_control_off_read_set
[  FAILED  ] test_scope_online_offline_power_unread
[  FAILED  ] test_scope_a7_property_10k
scope A7 property cases=10000 failing_cases=1464 violations=5680
A6 property cases=10000 failing_cases=0 violations=0
```

A3 and A5 (direct plan contract) already pass in red, as the ticket requires.
A1 fails with run status BAD_CONFIG (1) instead of OK (0) at
`tests/test_iems_ev_run.c:674`.

Green (commit `5ca85bf6`; `/tmp/p5-03c-ev-valid-verify/ctest-final.log` ctest
rc 0, `/tmp/p5-03c-ev-valid-verify/test-final-raw.log` test binary rc 0):

```
[==========] tests: 16 test(s) run.
[  PASSED  ] 16 test(s).
A6 property cases=10000 failing_cases=0 violations=0
scope A7 property cases=10000 failing_cases=0 violations=0
```

The per-pile class/clearing log lines required by the ticket:

```
scope A1: pile0 class=offline validate={offline_power} cleared={rated,min,need,real,time}; pile1 class=online validate={rated,need,min,real,time}
scope A2: pile0 class=invalid validate={} pile1 class=online
scope A4: pile0 class=offline validate={offline_power} cleared={rated,min,need,real,time}; pile1 class=online validate={rated} (control off)
```

## Hand calculations

A1 audit vector. Pile0 valid offline: need NaN, rated NaN, min -1, real +inf,
times -1, offline_power 3. Pile1 valid online: need 10, rated 60, min 1, real
5, times 10/0. limit 100, FCFS, control on.

- Validation: pile0 only `offline_power = 3` (finite >= 0); pile1 rated 60,
  need 10, min 1, real 5, times 10/0 all pass.
- offline_total = 3. Plan receives pile0 as `{valid, offline, 0, 0, 0, 0, 0, 0}`
  and pile1 unchanged. FCFS: `remain = 100 - 3 = 97`; power = need 10 (below
  rated 60, above min 1), so assigned 10, remain 87. Base: available
  `100 - 3 - 10 = 87`; min fill none (10 >= 1), need fill none (10 = need);
  total 13 <= 100; `idle_count` skips the offline pile and counts online piles
  with real == 0, so 0; remaining `100 - 3 - 10 = 87`.
- Setpoints: pile1 write true, value = assigned 10; pile0 write true, value =
  offline_power 3; assigned0 = 0.

A2 invalid garbage. Pile0 `!valid`: need/rated/min/real/offline_power NaN,
times -1. Pile1 online: need 10, rated 60, min 1, real 5, times 10/0. limit
100, FCFS.

- Control on: offline_total 0; pile0 maps all zero (`valid = false`); FCFS
  assigned 10; base remaining `100 - 10 = 90`; setpoints online value 10,
  pile0 write false / value 0.
- Control off: no plan; online assigned = value = rated 60, offline_total 0,
  remaining `100 - 60 = 40`; pile0 write false / value 0.

A3 participating fields. A valid offline pile with `offline_power = NaN` is
BAD_CONFIG in both modes (the control-off half is the discriminating one:
without the class check the run returns OK and writes NaN). A valid online
pile with `rated = NaN` is BAD_CONFIG in both modes. A valid online pile with
`real_power = -1` and control on is BAD_CONFIG: fail-closed deviation, v3
tolerates the -1 sentinel.

A4 control off. Pile0 valid offline: rated NaN, need NaN, min -1, real +inf,
times -1, offline_power 3. Pile1 valid online: rated 5, need NaN, min -1, real
+inf, offline_power NaN, times -1. limit 100, FCFS, control off. Only rated
(pile1) and offline_power (pile0) are read: online assigned = value = 5,
offline write 3 / assigned 0, remaining `100 - 3 - 5 = 92`, idle 0. Pile1
rated NaN is BAD_CONFIG.

A5 plan contract. A direct `iems_ev_alloc_plan` call with the same valid
offline pile (rated NaN, offline flag true, otherwise valid) is BAD_CONFIG and
zeroes assigned, because `plan_valid` still checks every field of every pile.
Run no longer hands it that field (A1 passes).

A7 scope property. 10k xorshift-generated cases: counts 0/1/2/3/30, three
strategies, both control modes, garbage from finite/negative values plus NaN,
+inf, -inf on every field, and occasionally a non-finite limit. The predicate
is rule 1 written over the input: `BAD_CONFIG` iff the limit is non-finite or a
valid pile's class fields are invalid. On OK it compares against the direct
plan over the rule-2-cleared mapping (control on) or the spec NO_STRATEGY
mapping (control off), plus write/value, remaining/idle/no_weight, determinism,
outputs beyond count and the unchanged pile array. 0 counterexamples.

## Mutations (A8)

Each mutation was applied to `cmd/iems/iems_ev_run.c`, rebuilt, run, logged,
then the file was restored from a byte-identical backup
(md5 `131fe41db601a7d8f88d650190b0a98e`) and rebuilt. The final restored tree
is the green run above (16/16).

| id | mutation | expected red | observed failing tests | log |
| --- | --- | --- | --- | --- |
| a | validate rated for every pile, including offline | A1 | A1, A2, A4, A7 (12 pass / 4 fail) | `/tmp/p5-03c-ev-valid-verify/mutation-a.log` |
| b | plan mapping keeps raw fields instead of clearing | A1 | A1, A2, A7 (13 pass / 3 fail) | `/tmp/p5-03c-ev-valid-verify/mutation-b.log` |
| c | `pile_offline_valid` returns true | A3 | A5, A3, A7 (13 pass / 3 fail) | `/tmp/p5-03c-ev-valid-verify/mutation-c.log` |
| d | control-off invalid pile writes `rated_kw` | A2 | A2, scope A2, A6, A7 (12 pass / 4 fail) | `/tmp/p5-03c-ev-valid-verify/mutation-d.log` |

Mutation excerpts:

```
mutation-a: scope A7 property cases=10000 failing_cases=727 violations=2713
mutation-b: scope A7 property cases=10000 failing_cases=597 violations=1821
mutation-c: scope A7 property cases=10000 failing_cases=287 violations=1147
mutation-d: scope A7 property cases=10000 failing_cases=736 violations=2640
```

## Guards (A9)

Commands run from the worktree; all rc 0.

| guard | rc | output line |
| --- | --- | --- |
| `check_no_dynamic_memory.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_stack_usage.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_alloc_null.py --root .` | 0 | `No violations.` |
| `check_component_boundary.py --root .` | 0 | `clean. Baseline owners: none` |
| `check_plane_isolation.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |
| `check_open_closed_plugins.py --root .` | 0 | `No new violations. 0 tracked debt item(s) remain pinned.` |

## Deviations and residual

1. Participating negative real / negative charge time stay BAD_CONFIG. v3
   tolerates the -1 sentinel; EdgeC fails closed. Sanctioned by ticket rule 4
   and covered by A3 (real -1) and the existing A5 control-on negative-time
   cases. The same values on a non-participating pile are ignored.
2. AVG sums charge time over every valid pile (v3:380-384), so clearing a valid
   offline pile's time changes its `all_time` contribution to 0 and the online
   start term to 1.0. The hub-piles builder already emits zeroed offline plan
   fields, so production is unaffected; the fixed vectors and the old A6 10k
   property (raw-plan oracle) still pass byte-identically.
3. Extreme double overflow is unchanged: two valid offline piles at
   `DBL_MAX` offline_power sum to +inf, and the plan's non-finite
   `offline_total` guard returns BAD_CONFIG although each field is finite. Out
   of scope here; the A7 generator bounds magnitudes so the stated
   `BAD_CONFIG` iff participating-field-invalid property is exercised.
4. The old A5 expectations for NaN/+inf/-1 `offline_power` on an online pile
   changed from BAD_CONFIG to OK. That is the narrowed rule, not a legal-vector
   change; A1-A4/A6 fixed expectations were not edited.
5. Not run, per ticket: full ctest, gates, ASAN. Not pushed or merged.
