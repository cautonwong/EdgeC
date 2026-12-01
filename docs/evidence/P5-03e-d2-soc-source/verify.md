# P5-03e-D2 verify: SOC 98/5 single source

Unit goal. Remove the node dispatch 98/5 second SOC source. The execution
clamp stays as defense in depth, but on every dispatch it takes its discharge
floor and charge ceiling from the coordinator's global SOC bounds, the c14
single source. Changing the coordinator bounds changes the node clamp with no
code change. No new setter, no SOC estimation change, no four-point SOC
convergence (H3), no stream 95/10 change.

Ticket. `/home/power/worktrees/migration/iems-followup-wbs-2026-11-30.md` §7;
W1 table in `/home/power/worktrees/migration/w1-specs-2026-12-01.md`.
Five-column spec: `docs/evidence/P5-03e-d2-soc-source/spec.md`.

Baseline main `09cb2384`. Worktree `/home/power/worktrees/d2-soc-source`,
branch `worktree-P5-03e-D2`, build root `/tmp/edgec-build/d2-soc-source`.
Not pushed, not merged. `/home/edge/EdgeC`, `/home/edge/test-platform` and the
other worktrees untouched. No `build/` inside the worktree.

## Commits

- Red `4c3a6a8b`: five-column spec, node clamp/source-scan tests, the 8005 sink
  integration test, and the test target's source-path definition. The
  production side is still the node literal, so the new behavior test, the
  source scan and the sink test fail; the coordinator settings target stays
  green.
- Green `ed80fa16`: the node clamp reads
  `iems_coordinator_get_soc_bounds(&node->coordinator, ...)` and fails closed
  on a read failure. One file, +10/-3.
- This evidence file is the third commit on the branch.

## Five-column spec to implementation

| Spec | Implementation |
| --- | --- |
| Rule: clamp bounds only from coordinator | `iems_node_dispatch_power` calls `iems_coordinator_get_soc_bounds(&node->coordinator, &soc_min_pct, &soc_max_pct)` each dispatch |
| Rule: charge zero at SOC >= ceiling, discharge zero at SOC <= floor | `permitted_kw < 0.0 && sys_avg_soc_pct >= soc_max_pct`; `permitted_kw > 0.0 && sys_avg_soc_pct <= soc_min_pct`; both edges inclusive |
| Rule: failed read fails closed | `!= 0` branch sets `permitted_kw = 0.0` and logs `IEMS Dispatch: SOC bounds unavailable, failing closed`; no literal fallback |
| Invariant: no 98/5 literal in the product path | `rg -n '98\.0|5\.0' cmd/iems/iems_node.c` returns no match (rc 1); the source-scan test fails if either token returns |
| Invariant: one SOC source, no new setter | The c14 `iems_coordinator_set_soc_bounds` remains the only setter; no API or config key was added |
| Default behavior outside the clamp unchanged | Coordinator defaults stay 10/95 (`iems_coordinator_init`); the execution sink, shadow publisher, 8005 contract, derating, watchdog, fire ladder, deadband and multi-PCS split are untouched |
| EnProtectDOD divergence | `iems_coordinator_apply_soc_bounds` still does not gate on `EnProtectDOD`; bounds are always retained. v3 gates with it; recorded, not changed |
| Tests: changed bounds move the node clamp | `test_iems_node_soc_bounds_follow_coordinator`; `test_a12_soc_bounds_follow_coordinator` exercises the 8005 sink path |

`test_iems_coordinator_settings.c` was not edited. Its existing
`test_set_soc_bounds` / `test_get_soc_bounds` already pin the c14 default 10/95,
the NULL rejection and the round trip; the new cross-module assertion lives in
`tests/test_iems_node.c`. This is a benign deviation from the WBS file list.

## Default behavior and the intended threshold change

The coordinator defaults are unchanged (`soc_min_pct=10.0`,
`soc_max_pct=95.0`). The node clamp therefore moves from the old literal 98/5
to 10/95 by default, which is the WBS §3.3 bug fix: the old node source let
charge continue between 95 and 98 while the configured policy had already
stopped at 95, and let discharge continue between 5 and 10. Normal-range
dispatch and every non-SOC path are unchanged; the existing
`test_iems_node_soc_boundaries` at SOC 99/3 still passes.

W1 says "默认行为与现在一致". Read literally against the thresholds that is
impossible while making the coordinator the single source, because the
coordinator default is 10/95, not 98/5. The reading used here is: coordinator
defaults and normal-range behavior do not change; the 95..98 / 5..10 change is
the recorded bug fix. Flagged for the operator.

Operator 2026-12-01 approved the change: merge with the coordinator 10/95
defaults. The old node 5/98 literal is judged inconsistent with the site
policy; the 95..98 charge and 5..10 discharge ranges are intentionally closed.

WBS inconsistency: §7 says "配置 95/10。SOC 4 禁放、6 放行". With a 10 floor,
SOC 6 is at or below the floor and must be blocked; 6 only passes under a 5
floor. The 95/10 test asserts the rule-derived SOC 11 passes, and the separate
5/95 case reproduces the WBS 4/6 example exactly.

## Independent expectation derivation

From the spec and the existing c14 default assertion (not from the new
implementation): the coordinator initializes `soc_min_pct=10.0` and
`soc_max_pct=95.0`. The rule zeros charge at `SOC >= soc_max_pct`. Therefore at
SOC 96 the expected charge result is 0 kW (`96 >= 95`), and at SOC 94 the
command passes (`94 < 95`). The red run confirmed the old node returned
-100 kW at SOC 96, so the treatment changes exactly where the spec says it
should.

## Commands and raw return codes

Build root configure:

```
$ cmake -S /home/power/worktrees/d2-soc-source -B /tmp/edgec-build/d2-soc-source \
      -GNinja -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
rc=0
```

Red run (production still at the literal):

```
$ ninja -j2 test_iems_node test_iems_pcs_sink test_iems_coordinator_settings
rc=0
$ ctest -R '^(test_iems_node|test_iems_pcs_sink|test_iems_coordinator_settings)$' \
      --output-on-failure
rc=8
  1/3 test_iems_coordinator_settings ... Passed
  2/3 test_iems_node ... Failed
      [ERROR] --- -100.000 != 0.000   tests/test_iems_node.c:142
      [FAILED] test_iems_node_soc_bounds_follow_coordinator
      [ERROR] --- 0x... != (nil)     tests/test_iems_node.c:205
      [FAILED] test_iems_node_no_soc_literal
  3/3 test_iems_pcs_sink ... Failed
      [ERROR] --- -100.000 != 0.000   tests/test_iems_pcs_sink.c:496
      [FAILED] test_a12_soc_bounds_follow_coordinator
  33% tests passed, 2 tests failed out of 3
```

Green and final run:

```
$ ninja -j2 test_iems_node test_iems_pcs_sink test_iems_coordinator_settings
rc=0
$ ctest -R '^(test_iems_node|test_iems_pcs_sink|test_iems_coordinator_settings)$' \
      --output-on-failure
rc=0
  1/3 test_iems_coordinator_settings ... Passed
  2/3 test_iems_node ... Passed
  3/3 test_iems_pcs_sink ... Passed
  100% tests passed, 0 tests failed out of 3
```

Literal scan:

```
$ rg -n '98\.0|5\.0' cmd/iems/iems_node.c
rc=1   (no output)
$ rg -n '98\.0' cmd/iems --glob '!tests/**' --glob '!docs/**'
rc=1   (no output)
```

Related guards, all after the production change:

```
$ python3 ci/scripts/check_iems_command_egress.py --selftest
rc=0   8/8 negative cases rejected; baseline rc=0
$ python3 ci/scripts/check_iems_command_egress.py --root .
rc=0   9 allowed egress occurrence(s); no bypass
$ python3 ci/scripts/check_iems_control_slave.py
rc=0
$ python3 ci/scripts/check_aggregate_boundary.py
rc=0   no new violations
$ python3 ci/scripts/check_plane_isolation.py
rc=0   no new violations
$ python3 ci/scripts/check_build_warnings.py \
      --log /tmp/edgec-build/d2-soc-source-green-build.log --root .
rc=0   no new violations
$ python3 ci/scripts/check_doc_references.py --root .
rc=0
$ python3 ci/scripts/check_doc_ref_content.py --root .
rc=0   466 reference(s) match the baseline content
```

The production and test line insertions shifted six `cmd/iems/iems_node.c`
citations and one `tests/CMakeLists.txt` citation in `docs/architecture/`.
The per-merge doc gates caught the drift. This branch refreshes
`06-product-domains.md` (node gate range, SOC clamp row, SOC fragmentation
item), `08-quality-and-gates.md` (guard registration line) and
`10-external-review-adoption.md` (`iems_node_write_tag` range), then regenerates
`ci/baseline/doc_ref_content.tsv` with `--update-baseline` after reviewing the
seven replaced entries. The D2 file boundary was widened by exactly these doc
and baseline references, required by the repository's deterministic gates.

## Mutations

Each mutation patched `cmd/iems/iems_node.c`, rebuilt the focused targets, ran
`ctest -R '^test_iems_node$'`, then restored the file with
`git checkout -- cmd/iems/iems_node.c` and reran the same build and test. Every
restore ran green with rc=0.

| # | Mutation | Red rc | Failing tests | Restore rc |
| --- | --- | --- | --- | --- |
| M1 | charge bound back to literal `98.0` | 8 | `soc_bounds_follow_coordinator`, `no_soc_literal` | 0 |
| M2 | discharge bound back to literal `5.0` | 8 | `soc_bounds_follow_coordinator`, `no_soc_literal` | 0 |
| M3 | swap the two bounds (charge uses floor, discharge uses ceiling) | 8 | 6 tests, including `soc_bounds_follow_coordinator` | 0 |
| M4 | keep the bounds read but remove both zero assignments | 8 | `soc_boundaries`, `soc_bounds_follow_coordinator` | 0 |
| M5 | ignore the getter (`if (0)`) so the initializers stay 0/100 | 8 | `soc_boundaries`, `soc_bounds_follow_coordinator` | 0 |
| M6 | make both edges strict (`>` / `<`) | 8 | `soc_bounds_follow_coordinator` (exact 80/20 edges) | 0 |
| M7 | delete the fail-closed branch, keep the getter call | 0 | none (equivalent mutant, see residuals) | 0 |

## Residuals

- The fail-closed branch is unreachable through the public API. `iems_node_t`
  embeds an initialized `iems_microgrid_coordinator_t`, and
  `iems_coordinator_get_soc_bounds` fails only on NULL arguments;
  `iems_node_dispatch_power` rejects a NULL node first. Mutation M7 therefore
  stays green. The branch is kept because WBS §7 requires fail-closed with no
  hardcoded fallback, and it costs three lines.
- `EnProtectDOD`: v3 gates `SOCmax`/`SOCmin` with it; EdgeC
  `iems_coordinator_apply_soc_bounds` does not gate and this slice does not
  change that. Whether a DOD-off site should bypass the bounds is still an open
  decision; it is not defaulted true.
- Live verification (WBS §7: drive the real node and BMS update interface to
  SOC 96 and 4 under the 95/10 config, record dispatch refusal logs and the
  8005 shadow) was not run. This focused slice covers the node dispatch and the
  8005 sink through the fake execution port; live needs a running product and
  the bench.
- Full battery (Release + coverage, full ctest, sanitizers, fanalyzer,
  `run_guard_selftest`, arch/formal) was not run; the caller scopes this task to
  focused tests and related guards.
- W1 "默认行为与现在一致" and the WBS "95/10 ... SOC 6 放行" phrases are
  ambiguous or inconsistent as described above; the rule-derived values are
  implemented and both readings are recorded here.
