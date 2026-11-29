# P5-03b c18b signed/FC read descriptor and six-channel grid sampling

Unit goal: give the Modbus read path a point-level descriptor with an explicit
function code and a signed-int16 flag, then extend the c10 observe samples from
four to six channels so the strategy tick carries real `grid_q_kvar`,
`grid_s_kva`, derived `grid_pf` and `grid_online`. The consumer is c19: PF/EV
stay off here, but the host tick now receives the q/s values v3's PF control
reads (`strategy_pf_ctrl.c`) and the s value the EV overload path reads.

Baseline `5661d012` (batch 3 integration tip, c18a merged). Worktree
`/tmp/iems-p5-03b-c18b-signed-samples/wt`, branch
`worktree-P5-03b-c18b-signed-samples`. Not pushed, not merged.
`/tmp/iems-integration`, `/home/edge/EdgeC` and `/home/edge/test-platform` were
not touched.

## Commits

- Red D1/D2 `9cf76a48`: the public read descriptor and the two `modbus_map_t`
  fields exist so the new tests compile; the drivers still send FC3 and decode
  unsigned, and the factory returns only the default. Build rc 0; the new
  vectors fail.
- Green D1/D2 `63a2f38e`: both drivers parse the descriptor, encode its FC,
  sign-extend a single register only, and reject a wrong length or FC; the
  factory returns three `static const` descriptors; 1005/1006 rows carry
  `read_fc = 0x04` and the signed flag; the poll scheduler passes the pointer
  into `edge_api_read_tag_ex`.
- Red D3/D4 `09a39250`: cfg, build and read signatures take six channels, but
  build still writes zero q/s/pf and false `grid_online`, read still touches
  four slots, observe still uses the four-tag default and the log has no
  q/s/pf.
- Green D3/D4 `215d8cd3`: six-channel validation and conversion, derived pf
  and online, the six-tag observe default and the q/s/pf log fields.
- Evidence: this file (follow-up commit).

`git diff --stat 5661d012..215d8cd3` (before this file): 19 files changed, 718
insertions, 162 deletions. Most of that is tests, including the new vector file.

## Data shapes

- `foundation/include/modbus_codec.h`: `modbus_read_desc_t { uint8_t fc;
  bool signed_value; }` next to `modbus_write_desc_t`.
- `foundation/include/contract_data_types.h`: `modbus_map_t` gains
  `uint8_t read_fc` (0 = FC3 default) and `bool signed_value`.
- `cmd/iems/iems_driver_adapter.h/.c`:
  `const modbus_read_desc_t *iems_driver_adapter_modbus_read_desc(uint32_t
  tag_id)` returns the FC3-u, FC4-u or FC4-s `static const`, or NULL for a tag
  outside the Modbus table.
- `adapters/io_drivers/src/modbus_rtu_driver.c` and
  `modbus_tcp_driver.c`: the request struct carries `fc` and `signed_value`.
  `req_prepare` defaults them to FC3/unsigned; a non-NULL read descriptor is
  accepted only at exactly `sizeof(modbus_read_desc_t)` with `fc` 3 or 4.
  Encode uses `p->fc`. Decode sign-extends only when `signed_value &&
  quantity == 1`; two registers keep the old u32/ABCD path.
- `cmd/iems/iems_strategy_samples.h`: cfg adds `grid_reactive_power` and
  `grid_apparent_power`; build takes `raw[6]` and no longer takes a
  caller-supplied `grid_online`; read fills `raw[6]` in the order 1003, 8001,
  4003, 4001, 1005, 1006.
- `cmd/iems/iems_app_observe.c`: default cfg adds 1005/1006 at scale 0.1,
  invert false; `tags_valid` covers six; the tick reads six.
- `cmd/iems/iems_app_lifecycle.c`: the `[IEMS-OBSERVE]` line carries
  `q=%.3f s=%.3f pf=%.3f`.

## Independent expected-value derivation

The tests do not read expected values back from the implementation. The driver
vectors are hand-written Modbus frames, and the samples values come from the
five-column spec.

- Signed q. v3 `GRID_METER.ReactivePower` is 30315, `int`/AB, coefficient 10,
  FC4 (`/home/edge/iems_v3/config/tag_addr_map.json:166`, packed as a `short`
  at `src/modbus_tcp_ser.c:449`). A one-register wire value `0xFFFF` is int16
  -1, so EdgeC raw -1 x scaler 0.1 = -0.1 kvar. The same bytes decoded
  unsigned are 65535 x 0.1 = 6553.5. That pair is D1's sign vector.
- Unsigned s. v3 `ApparentPower` is the same int/AB/coefficient 10 encoding but
  is a magnitude. `0xFFFF` must stay 65535 -> 6553.5 kVA; no sign extension.
- pf. `p = 10 kW`, `s = 10.44 kVA`, so `pf = 10 / 10.44 = 0.9578544061...`.
  `12 / 10.44 = 1.1494...` is outside [-1, 1], so the spec's clamp gives 1.0;
  `-12 / 10.44` gives -1.0. `s = 0` makes p/s undefined, so the spec's guard
  gives 0, not a division.
- pf sign. The five-column rule is `grid_pf = clamp(p / s, -1, 1)`, so the sign
  follows grid P. A2's "-0.958 for q = -3" therefore needs P = -10 kW; with
  P = +10 the same q gives +0.958. The test pins both: P = -10 with q = -3
  gives -0.9578544, and P = +10 with the same q gives +0.9578544, while
  `grid_q_kvar` stays -3 in both. This is the only place the ticket prose and
  the ticket formula disagree; the formula wins (see Decisions).
- q raw sign. `-30 x 0.1 = -3 kvar`, not 3; `-3 x 1.0` with invert gives -3.

## Commands and raw output

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target test_modbus_read_desc test_modbus_v3 \
  test_modbus_write_desc test_iems_tag_catalog test_iems_protocol_routes \
  test_iems_strategy_samples test_iems_app_observe test_iems_app_observe_app -j4
LD_LIBRARY_PATH=$PWD/.local/linux-x86_64/lib ctest --test-dir build -R \
  'test_modbus_read_desc|test_modbus_v3|test_modbus_write_desc|test_iems_tag_catalog|test_iems_protocol_routes|test_iems_strategy_samples|test_iems_app_observe$|test_iems_app_observe_app' \
  --output-on-failure
```

Configure rc 0. Red D1/D2 build rc 0, ctest rc 8
(`/tmp/p5-03b-c18b-verify/red-d12-ctest.log`):

```
[  FAILED  ] test_read_desc_fc4_request_frames
[  FAILED  ] test_rtu_signed_decode
[  FAILED  ] test_tcp_signed_decode
[  FAILED  ] test_read_desc_rejects_bad_length
[  FAILED  ] test_read_desc_rejects_bad_fc
[  FAILED  ] test_new_grid_q_s_tags
[  FAILED  ] test_modbus_read_desc_factory
50% tests passed, 2 tests failed out of 4
```

Red D3/D4 build rc 0, ctest rc 8
(`/tmp/p5-03b-c18b-verify/red-d34-ctest.log`):

```
[  FAILED  ] test_a1_normal
[  FAILED  ] test_a2_q_sign_and_pf
[  FAILED  ] test_a2_pf_clamp_and_zero_s
[  FAILED  ] test_a4_validation_matrix
[  FAILED  ] test_a5_negative_load
[  FAILED  ] test_a6_read_port
[  FAILED  ] test_a7_property
 7 FAILED TEST(S)                      (test_iems_strategy_samples)
[  FAILED  ] test_a1_normal_tick
[  FAILED  ] test_default_cfg_six_channels
[  FAILED  ] test_a9_init_and_tick_guards
[  FAILED  ] test_a8_app_assembly_zero_write_sentinel   (4 != 7 log fields)
```

The app-probe tests after A8 are red-only cascade: the A8 assert aborts before
`iems_app_destroy`, so the process-wide app owner stays claimed. They are green
once A8 passes.

Green build rc 0, 0 warnings (`/tmp/p5-03b-c18b-verify/green-all-build.log`),
ctest rc 0, 8/8 (`green-all-ctest.log`). Per-target counts, binaries run
directly:

| Target | Tests | rc |
| --- | --- | --- |
| test_modbus_v3 | 16 | 0 |
| test_modbus_read_desc | 7 | 0 |
| test_modbus_write_desc | 10 | 0 |
| test_iems_strategy_samples | 8 | 0 |
| test_iems_app_observe | 14 | 0 |
| test_iems_app_observe_app | 17 | 0 |
| test_iems_tag_catalog | 15 | 0 |
| test_iems_protocol_routes | 11 | 0 |

## Mutation table

Each mutation is applied to the green tree, the affected target rebuilds, the
tests run, then the file is restored with `git checkout` and rebuilt green.
Logs are `/tmp/p5-03b-c18b-verify/mutation-<id>-{build,test,restore}.log`.

| Id | Mutation | Observed red | Failing case |
| --- | --- | --- | --- |
| a | drop the int16 sign extension in both drivers | test rc 2; `value == cases[i].want is not true`, `value == -1.0 is not true` | `test_rtu_signed_decode`, `test_tcp_signed_decode` |
| b | encode `MODBUS_FC_READ_HOLDING_REGS` instead of `p->fc` in both drivers | test rc 1; `3 != 4` | `test_read_desc_fc4_request_frames` |
| c | remove the pf clamp (`grid_kw / grid_s_kva`) | test rc 3; `actual=1.149425287356 expected=1.000000000000` | `test_a2_pf_clamp_and_zero_s` (plus A5/A7 clamp cases) |
| d | remove the `s > 0` guard (`clamp_unit(p / s)`) | test rc 2; `actual=1.000000000000 expected=0.000000000000` | `test_a2_pf_clamp_and_zero_s` (A3 s=0 case), property |
| e | factory returns a stack-local descriptor | test rc 1; `(nil) == (nil)` on the static-lifetime case | `test_modbus_read_desc_factory` |

Every restore rebuilt rc 0 and ran rc 0; the worktree is clean afterwards.

Mutation e also emits `-Wreturn-local-addr` on the mutated factory, but the
test fails independently of the warning: the lifetime case holds a descriptor
across a nested call, poisons 2 KiB of stack with `volatile` writes, then
dereferences it. A stack descriptor is overwritten; the static one survives.

## Guard results

All six ticket guards, the SRP check and the composition-root budget are rc 0
on the green tree (`/tmp/p5-03b-c18b-verify/guards/<name>.log`).

| Guard | rc | Last line |
| --- | --- | --- |
| check_no_dynamic_memory.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_stack_usage.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_alloc_null.py | 0 | No violations. |
| check_component_boundary.py | 0 | clean. Baseline owners: none |
| check_plane_isolation.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_open_closed_plugins.py | 0 | No new violations. 0 tracked debt item(s) remain pinned. |
| check_single_responsibility.py | 0 | All files and functions respect Single Responsibility bounds. |
| check_composition_root_budget.py | 0 | clean. 16 root(s). |

## Decisions

1. pf sign follows grid P, not q. The five-column formula is
   `clamp(p / s, -1, 1)`. The ticket's A2 prose ("q = -3 -> pf = -0.958")
   only holds when P is negative, so the test uses P = -10 for the negative
   case and separately pins that positive P with the same q stays positive.
   v3 uses `fabs` for its PF target, so the site sign convention is not
   settled; the observe header records it as residual.
2. The read descriptor is limited to FC3/FC4. `req_prepare` rejects any other
   `fc`, so a bad consumer descriptor cannot turn a read into FC5/FC6.
3. `grid_online` is derived, not accepted. Because validation is fail-closed
   over all six channels, a built tick is always fresh on all three grid
   channels; the parameter was removed so a caller cannot override it.
4. 1006's `signed_value = false` is written explicitly on the row even though
   it is the zero default, so the magnitude intent is not an accident of
   initialization.
5. The scheduler passes the factory result for every tag. Tags outside the
   Modbus table get NULL; a tag that exists in both the Modbus and CAN tables
   (4001 today) gets a descriptor that non-Modbus drivers ignore on read
   (`driver_can.c`, `driver_dlt645.c`, `driver_iec104.c` all `(void)point_desc`).

## Residual risks

- Observe q/s scale may double-apply the coefficient. The poll path passes
  `iems_driver_adapter_tag_scale` into `edge_api_read_tag_ex` and
  `req_driver_legacy.c:135` multiplies the decoded raw by it, so the DataHub
  shadow for 1005/1006 already holds kvar/kVA (the 0.1 row scaler). The ticket
  sets the observe sample cfg to 0.1, which multiplies again at the tick
  boundary. The unit tests follow the port contract (the fake port returns raw
  wire values), so they pass, but a live poll would put 0.3 kvar in the tick
  for a 3 kvar meter. Either the two cfg scales should be 1.0 or the point
  table scaler must not be applied before the shadow. This is the main open
  decision for c19; it is not changed here because D4 pins scale 0.1.
- 1003 stays untouched: key 12, length 2, scaler 1.0, metadata min 0. The v3
  30311 alignment is still a separate config migration.
- Read and write descriptors are both 2 bytes, so length alone cannot tell
  them apart. A caller that passes a `modbus_write_desc_t` as a read descriptor
  is accepted if its first byte is 3 or 4 (for example `MODBUS_WRITE_I32` is
  type 3). Only the product call sites and the static factory construct read
  descriptors today; the ticket does not add a type tag.
- Mutation e was proven red by the stack-poison lifetime test, not by an ASan
  run of `edge_api_read_tag_ex`'s async setup. The ASan matrix was excluded by
  the dispatch instructions; the main thread runs it on the merged tree.
- The driver decode still accepts a response FC3 for an FC4 request (and vice
  versa). The ticket only asked that FC4 be explicitly accepted; matching the
  reply FC to `p->fc` would be a stricter follow-up.
- Not run in this slice, by instruction: full ctest, ASAN matrix, arch gates,
  fanalyzer. The main thread runs the battery after merge.
