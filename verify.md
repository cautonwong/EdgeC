# P5-03c PF-command verification (2026-11-27)

Unit goal: replace the v3 PF RUNNING command math with `iems_pf_command`, a
pure function that turns the gain state and one cycle of measurements into
`q_cmd` plus typed flags. Gain is
`clip(1.5*sqrt(acos(|pf|)/acos(|pf_target|)), 0.3, 1.0)`; the command is
feedforward plus derated proportional feedback over the effective plant gain,
then `q_avail` clip, 3% ramp and the no-response freeze, in that order.

Supersedes `p5-03c-pf-command-2026-11-27.md`'s evidence slot and the previous
`verify.md` (EV-overload).

- Worktree `/tmp/iems-p5-03c-pf-command/wt`
- Branch `worktree-P5-03c-pf-command`
- Base `integration-night-2026-11-27` `2b0cd7eb`
- Red commit `9f4dc729` (tests + test registration; module absent)
- Green commit `de100f89` (module + library registration)

## Live v3 source of truth

`/home/edge/iems_v3/src/ems/strategy/strategy_pf_ctrl.c`:

- `pf_calculate_target` :167-204. `theta_target = acos(pf_clip(|pf_target|,0.01,1.0))`,
  `theta_cur = acos(pf_clip(|pf|,0.01,1.0))`, `ratio = theta_target > 0.01 ?
  theta_cur/theta_target : 1`, `1.5*sqrt(ratio)` clamped to [0.3, 1.0] (:198-204).
- RUNNING command :819-880. `g_use` = `PF_GAIN_ID_MAX` until identified, then
  `max(plant_gain_id, PF_GAIN_ID_MIN=0.50)` (:821-826); `ff =
  q_load_estimate - q_target` (:828); PID with `Kp=gain_eff`, `Ki=Kd=0`
  (:831-835); `q_fb *= PF_FB_DERATE 0.30` (:839); `m = (ff+q_fb)/g_use`
  (:841); clip at `q_available_max > 0.1` (:844-846); ramp `q_available_max *
  PF_RAMP_RATIO 0.03` with strict `fabs(delta) > ramp_max` (:850-855); freeze
  at `noresp_cnt > 0 && fabs(q_cmd) > fabs(q_cmd_model)` (:860-862).
- Constants :39-40 `PF_FB_DERATE 0.30`, `PF_RAMP_RATIO 0.03`; :33-34
  `PF_GAIN_ID_MIN 0.50`, `PF_GAIN_ID_MAX 2.00`.

The module reuses `iems_pf_gain_effective` for `g_use`, so a NULL gain state
reads as `PF_GAIN_ID_MAX` (2.0), exactly as v3 before identification.

## Hand derivations (from the spec, not from a run)

- A1 `pf=0.99, target=0.9`: `acos(0.99)=0.14153947332442729`,
  `acos(0.9)=0.45102681179626236`, ratio `0.31381609612238182`,
  `1.5*sqrt(ratio)=0.84028936460921555`. Ticket rounds this to 0.8403.
- A1 `pf=0.5, target=0.9`: ratio `2.3218077591130823`, raw `2.2856218974`,
  clamp to 1.0.
- A1 `pf=0.9999, target=0.9`: raw `0.2656130371`, clamp to 0.3.
- A1 `pf=1.0, target=0.9`: `theta_cur=0`, ratio 0, raw 0, clamp to 0.3.
- A1 `pf=0.95, target=1.0`: `theta_target=0` takes the ratio-1 branch, raw
  1.5, clamp to 1.0.
- A1 non-finite pf or target: 0.3 (clamp floor).
- A2 `ff = 100 - 0 = 100`; `q_fb = 0.3*(0-0)*0.3 = 0`; `g_use = 2.0`;
  `m = 100/2 = 50`. `q_avail=1000` gives `ramp_max = 30`; `prev=50` leaves
  delta 0, so no flag.
- A3 `ff = 20 - 10 = 10`; `q_fb = 0.3*(10-0)*0.3 = 0.9`;
  `m = 10.9/2 = 5.45`. `q_avail=0` disables clip and ramp.
- A4 identified `G=0.9` gives `g_use=0.9`; `m = 10.9/0.9 = 12.11111111111111`.
- A5 `clip(50, -4, 4) = 4`, `clip(-50, -4, 4) = -4`; `prev` at the bound
  keeps the ramp quiet.
- A6 `ramp_max = 1000*0.03 = 30`; `50 -> 30`, `-50 -> -30`; delta exactly
  30 is not ramped because v3 compares with strict `>`.
- A7 `|50| > |10|` freezes at 10; `noresp=0` and `|50| <= |100|` do not
  freeze; with `q_avail=1000` the command ramps 50 -> 40, then freezes at 10
  with both `ramped` and `frozen` set.
- A8 invalid: NULL cfg/input, any non-finite input field, `ramp_ratio` in
  `{0, 1.5, NaN}`, `feedback_derate` in `{-0.1, 1.5, NaN}`. The closed edges
  `ramp_ratio=1` and `feedback_derate=1` are valid: `ff=10`,
  `q_fb=0.3*10*1=3`, `m=13/2=6.5`.

## Acceptance commands and raw results

Configure:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCOVERAGE=ON \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON          # rc=0
```

Red, at `9f4dc729`:

```sh
cmake --build build --target test_iems_pf_command -j2
```

```text
/tmp/iems-p5-03c-pf-command/wt/tests/test_iems_pf_command.c:31:10: fatal error: iems_pf_command.h: No such file or directory
compilation terminated.
ninja: build stopped: subcommand failed.
```

Build and test at `de100f89`:

```sh
cmake --build build --target test_iems_pf_command test_iems_pf_gain -j2   # rc=0
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build \
  -R 'test_iems_pf_command|test_iems_pf_gain' --output-on-failure
```

```text
1/2 Test #144: test_iems_pf_gain ................   Passed    0.00 sec
2/2 Test #145: test_iems_pf_command .............   Passed    0.00 sec

100% tests passed, 0 tests failed out of 2
```

Direct run of the case log:

```sh
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ./build/tests/test_iems_pf_command
```

```text
[A1] gain_eff(pf=0.98999999999999999,target=0.90000000000000002)=0.84028936460921555 | expect 0.84028936460921555
[A2] ff=100 q_fb=0.3*(0-0)*0.3=0 g_use=2 m=50 prev=50 ramp_max=30 -> q=50 gain_eff=0.29999999999999999 clipped=0 ramped=0 frozen=0
[A3] ff=10 q_fb=0.3*10*0.3=0.9 g_use=2 m=10.9/2 -> q=5.4500000000000002 | expect 5.45
[A4] g_use=0.9 m=10.9/0.9 -> q=12.111111111111111 | expect 12.11111111111111
[A5] m=50 q_avail=4 prev=4 -> q=4 clipped=1 ramped=0
[A6] m=50 prev=0 ramp_max=1000*0.03=30 -> q=30 ramped=1
[A6] m=30 prev=0 delta=ramp_max=30 -> q=30 ramped=0
[A7] m=50 prev=10 noresp=1 -> q=10 frozen=1
[A7] clip/ramp then freeze: m=50 ramp->40 prev=10 noresp=1 -> q=10 ramped=1 frozen=1
[A8] ramp_ratio=1, derate=1: ... m=13/2 -> q=6.5 | expect valid 6.5
[A9] property 10k: clipped=1510 ramped=5672 frozen=1572 counterexamples=0
[  PASSED  ] 8 test(s).
```

Five guards (A11), each rc=0:

```text
check_no_dynamic_memory rc=0    ✅ [ZERO_DYNAMIC_MEMORY_GUARD] No new violations.
check_stack_usage rc=0          ✅ [STACK_USAGE_GUARD] No new violations.
check_alloc_null rc=0           ✅ [ALLOC_NULL_GUARD] No violations.
check_component_boundary rc=0   ✅ [COMPONENT_BOUNDARY_GUARD] clean.
check_plane_isolation rc=0      ✅ [PLANE_ISOLATION_GUARD] No new violations.
```

Logs: `/tmp/p5-03c-pf-command-verify/` (`red-build.log`,
`green-build.log`, `green-test.log`, `test-output.log`, `guards.log`,
`mutation-*.log`).

## Mutations (A10)

Each mutation was applied to `de100f89`, rebuilt, run, then reverted to a
clean tree and green again.

| # | Mutation | Failed tests | Observed red | Log |
| --- | --- | --- | --- | --- |
| a | `feedback_derate` hardcoded 1.0 | `test_derate_and_identified_gain`, `test_property_10k` | A3 q=6.5 expect 5.45; A9 counterexamples | `mutation-a-derate-1.0.log` |
| b | `ramp_ratio` hardcoded 1.0 | `test_ramp`, `test_freeze`, `test_property_10k` | A6 q=50 ramped=0 expect 30 ramped | `mutation-b-ramp-1.0.log` |
| c | freeze block removed | `test_freeze`, `test_property_10k` | A7 q=50 frozen=0 expect 10 frozen | `mutation-c-no-freeze.log` |
| d | `gain_eff` uses raw ratio, no sqrt | `test_gain_eff`, `test_property_10k` | A1 pf=0.99 -> 0.4707241442 expect 0.8402893646 | `mutation-d-raw-ratio.log` |

Each log ends with the restored run: `[ PASSED ] 8 test(s).`

## Assumptions and deviations

1. Ticket A2 gives `q_avail=1000` with `q_cmd 50, no flags` but no
   `q_cmd_model_prev`. With `prev=0` the ramp rule would emit 30 and set
   `ramped`, so the fixture uses `prev=50` (delta 0). Ticket A5 has the same
   gap; the fixture uses `prev=4` / `prev=-4`, the previously clipped
   command.
2. The module rejects a computed `q_cmd` that is non-finite even when all
   inputs were finite (intermediate overflow). This keeps the ticket
   invariant `valid => q_cmd finite`; v3 has no such guard, and no A-vector
   uses extreme inputs.
3. `q_avail_kvar <= 0.1` disables both clip and ramp, per the explicit v3
   gate. A negative availability is not rejected; the caller (safety/alloc
   slices) owns availability. Recorded as a residual, not reinterpreted.
4. On invalid output the whole struct is zeroed, so `gain_eff=0` as well.
   The ticket only fixes `valid=false`, `q_cmd=0` and false flags.
5. v3's PID output clamp of +/-1e6 is omitted as the ticket directs; it
   cannot fire in the normal range.
6. The change adds 599 lines (81 impl, 97 header, 417 tests, 4 CMake) versus
   the ticket's <450 expectation. The test carries the full A1-A9 matrix; no
   production code beyond the two module files was added.

## Residuals

- No caller yet: coordinator/dispatch wiring, `q_avail` sourcing and feeding
  `noresp_count` from the safety state belong to later slices.
- No v3 trajectory comparison (P0-04a) and no overshoot state machine.
- `q_cmd_model_prev` is an input; the caller must feed back the emitted
  command. The gain state is read-only here.

## Fix round 2026-11-28: feedback sign and ramped flag

Interrogation confirmed two defects against live v3:

1. [High] The feedback sign was inverted. v3 calls
   `PIDController_Update(&ctx->pf_pid, q_pcc_filtered, q_target)`
   (strategy_pf_ctrl.c:832-833) and pid.c computes
   `error = setpoint - measurement`, so
   `q_fb = gain_eff*(q_pcc - q_target)*derate`. The module used
   `(q_target - q_pcc)`. The ticket itself carried the wrong formula, so the
   test goldens agreed with the defect. Corrected goldens: A3
   `(10 - 0.9)/2 = 4.55`, A4 `9.1/0.9 = 10.1111111111`, A8 edge derate=1
   `(10 - 3)/2 = 3.5`.
2. [Low] `ramped` was set whenever the ramp branch fired, even when rounding
   made the ramp result equal the post-clip value. The ticket invariant says
   `ramped` iff the ramp changed the value. Fixed with a comparison; A6 now
   includes the IEEE boundary `prev=9.7, q_cmd=10, ramp_max=0.3`, where
   `|10-9.7| = 0.3000000000000007 > 0.3` but `9.7+0.3` rounds back to 10.

Test logs now print computed `ff/q_fb/m` intermediates instead of literals.

Red first (corrected tests, old module):

```
[A3] ff=10 q_fb=-0.89999999999999991 g_use=2 m=4.5499999999999998 -> q=5.4500000000000002 | expect 4.55
[  ERROR   ] --- fabs(actual - expected) <= eps is not true
[  FAILED  ] test_derate_and_identified_gain
```

Green after the fix (direct run):

```
[A3] ff=10 q_fb=-0.89999999999999991 g_use=2 m=4.5499999999999998 -> q=4.5499999999999998 | expect 4.55
[A4] g_use=0.9 m=10.111111111111111 -> q=10.111111111111111 | expect 10.11111111111111
[A8] ramp_ratio=1, derate=1: ff=10 q_fb=-3 m=3.5 -> q=3.5 | expect valid 3.5
[A6] m=500 clip->10 prev=9.7 ramp_max=0.29999999999999999 -> q=10 ramped=0 | expect 10, not ramped
[A9] property 10k: clipped=2001 ramped=5735 frozen=1989 counterexamples=0
100% tests passed, 0 tests failed out of 1
```

Mutations (each red, restored green):

```
sign_revert    test=3  FAILED test_derate_and_identified_gain
derate_hard1   test=2  FAILED test_derate_and_identified_gain
ramp_hard1     test=3  FAILED test_ramp
no_freeze      test=2  FAILED test_freeze
ramped_always  test=1  FAILED test_ramp
```

Five guards on the fixed tree: `check_no_dynamic_memory`,
`check_stack_usage`, `check_alloc_null`, `check_component_boundary`,
`check_plane_isolation` all rc=0. Logs under
`/tmp/p5-03c-pf-command-verify/fix-*.log` and `mutation-*.log`.
