# IEMS-G2 in-repo slice: PCS read capability state, traps, coverage

Status: 2026-12-11. Scope is the in-repo half of route G2 (PCS pilot vertical
slice). Real PCS hardware, real v3 inputs and the v3 double-run stay BLOCKED;
see `gate.md`. This spec is the five-column contract for the new in-repo
pieces; it does not claim the G2 gate.

## 业务规则（输入 → 输出）

1. Capability state. The PCS read capability has exactly three states:
   `old` (v3 authoritative, EdgeC read-only), `shadow` (EdgeC reads beside
   v3, control dry-run) and `new` (EdgeC authoritative). Parsing accepts only
   the exact lowercase literals `old`, `shadow`, `new`.
2. Control gate. A control command is allowed only in `new`. `old` and
   `shadow` both deny: v3 owns the device in `old`, and no command may reach
   hardware while both stacks are being observed.
3. Coverage. `coverage.py` derives the PCS read point set from
   `targets/iems/mappings/iems_modbus_mapping.yaml` (read-only points with a
   device slot), cross-checks each point against the point model and the
   generated mapping header, and emits `coverage.json`. Counts are computed
   from the table, never typed into the file.
4. Traps. Nine trap classes — sign, scale, endianness, BCD, 32-bit split,
   timestamp, quality, alias, range — each carry a spec-derived expected value
   and at least one realistic misport that must be rejected.
5. Shadow proof. With shadow active, every control entry point (aggregate-root
   tag write, PCS command sink, power dispatch, emergency trip) must reject
   before the execution port; the fake execution port records zero calls and
   the 8005 shadow value is unchanged.

## 不变量（任何时刻必须成立）

- `iems_capability_state_parse` never writes `*out` on failure and never
  accepts a non-literal spelling (case, whitespace, empty, numeric).
- `iems_capability_control_allowed` is true only for `IEMS_CAPABILITY_NEW`.
- The coverage denominator is the number of selected rows in the point table;
  renaming or deleting a row changes the report without editing the tool.
- A trap's expected value is derived from the protocol/point-table rule stated
  in its comment, not read back from the implementation.
- Shadow mode issues zero execution writes and does not mutate the 8005
  shadow value.

## 可观测输出

- `iems_capability_state_parse` return code and state value.
- `coverage.json`: capability, source, state, total, bound, new/shadow/old
  counts, per-point rows, unbound list.
- CTest assertions: correct target equals expectation; planted-wrong target
  differs from it.
- Shadow fake execution call count and the 8005 shadow reading.
- Logged denial paths (existing `IEMS shadow gate` lines).

## 验收判据（期望值）

| Case | Expected (spec) | Derivation |
| --- | --- | --- |
| parse `old` / `shadow` / `new` | OK, matching enum | rule 1 |
| parse `New`, `new `, ``, NULL, `0`, `1` | -1, out untouched | exact literal |
| control_allowed old/shadow/new | false/false/true | rule 2 |
| coverage shadow, table as committed | total 10, bound 10, new 0, shadow 10, coverage 0.0 | 10 RO points with a device slot (20 rows - 10 DIDO slotless) |
| coverage new, same table | new 10, coverage 1.0 | rule 3 + state applied to all points |
| sign: FC4 I16 `0xFFFE` | -2 | two's complement; unsigned misport gives 65534 |
| scale: raw -1234 for 1005 | -123.4 kvar | point table scale 0.1; no-scale misport gives -1234 |
| endianness: registers `0x1234,0x5678` | 305419896 (0x12345678) | ABCD high word first; BADC misport gives 0x34127856 |
| 32-bit split: registers `0x0001,0x0002` | 65538 | value = hi*65536 + lo; low-word-first misport gives 131073 |
| BCD: bytes `0x12,0x34`, 2 decimals | 34.12 | DLT645 little-endian BCD; nibble-swap misport gives 43.21 |
| timestamp: 1_500_000_000 ns | 1500 ms | ns/1e6; us misport gives 1500000 |
| quality: one sample quality=1 | build rejected | sample boundary requires quality==0 |
| alias: `GRID_REACTIVE_POWER` | tag 1005 | point model exact name |
| alias: `grid_reactive_power` | -1 | exact match, no normalization |
| alias: `EMS.ActivePower` | -1 | known old name, tag unmapped |
| range: command 600 kW / -600 kW | execution 500 / -500 kW | 8005 tag contract min/max ±500 |
| shadow: write 8005, apply command, dispatch, trip, write 1003 | all `IEMS_WRITE_DENIED_SHADOW`, 0 exec calls, 8005 remains 55 | rule 5 |

## G2 reactive Q closed loop (gap closure, 2026-12-12)

Scope: the in-repo half of the missing PF reactive closed loop. Real per-PCS
telemetry, hardware Q egress and field sign/scale stay BLOCKED (see gate.md).
Source anchors: v3 `src/ems/strategy/strategy_pf_ctrl.c:252-291` (availability),
`:294-448` (allocation), `:819-880` (command/ramp/clip).

### 业务规则（输入 → 输出）

1. Q availability. The injected PCS roster (`iems_pcs_reading_t`, one row per
   PCS) carries `p_kw` (signed kW), `p_max_kw` (per-PCS active rating, kW) and
   `weight` (cabinet scale). For an online, valid row with finite `p_kw` and a
   finite positive `p_max_kw`:
   `p_cur = |p_kw|`; `c = p_max_kw > p_cur ? sqrt(p_max_kw^2 - p_cur^2) : 0`.
   `q_avail_kvar = Σ c` over those rows. Inputs are kW, the result is kvar; the
   producer owns wire-to-kW conversion. v3 sums the same per-PCS `c`.
2. PF units. Each roster row becomes one `iems_pf_alloc_unit_t`:
   `weight` = producer weight (`<= 0` or non-finite reads as 1.0, v3 :324),
   `p_max_kw`, `p_cur_kw = |p_kw|`,
   `eligible = valid && online && finite && p_max_kw > 0`. An ineligible row
   contributes 0. A missing rating (`p_max_kw <= 0`) is not replaced by v3's
   50 kW fallback: an unknown rating has no defined capacity.
3. PF limits and deadband. PF target and deadband are dimensionless (target
   default 0.97, deadband default 0.02 in 0.02..0.2). With `q_avail > 0.1`,
   the command clips to `[-q_avail, q_avail]`, ramps by `q_avail * 0.03`, and
   the allocator clamps each per-PCS percentage to `[-100, 100]`
   (`iems_pf_command`, `iems_pf_alloc`; already Tested (fixture)).
4. Q egress. The strategy host exposes `pcs_q_kvar` (kvar, PF meter sign) and
   `has_pcs_q` (the group set the Q bit this beat). The control loop sends it
   after the P allocation as a Q-only `iems_pcs_command_t` (Q bit, no P bit)
   through the one 8005 sink. The sink validates it, applies it to the PCS
   controller (`current_reactive_kvar`) and never writes the 8005 P tag. A P
   command may carry both bits; the 8005 contract clamp and the 0.5 kW
   deadband apply to P only. A P-only command preserves the independently
   applied Q (the P safety ladder's internal Q=0 is restored); only an
   explicit Q command or the SAFETY path changes Q. The Q command is sent when
   the Q value changes; when the group drops the Q bit, one 0 is sent to clear
   a previously applied target.
5. Gates. Shadow denies any command before the controller: zero execution
   writes, 8005 unchanged, `current_reactive_kvar` unchanged. Only STRATEGY
   Q commands are accepted in auto; the SAFETY path is a zero-power P command
   and leaves Q at 0.

### 不变量（任何时刻必须成立）

- No roster (NULL or count 0): `q_avail_kvar` 0 and PF pointers NULL/count 0
  (fail-closed).
- `q_avail_kvar >= 0`; charge and discharge of the same magnitude give the
  same `c`.
- An offline, invalid, non-finite or rating-less row is ineligible, never a
  guessed value.
- Q sign is carried unchanged from the PF meter coordinates to the controller.
- Q never writes 8005; the only 8005 execution writer is the P path inside
  `iems_node_apply_pcs_command`; shadow changes no controller state.
- P contract ±500 kW, the 0.5 kW deadband and the heartbeat are unchanged.

### 可观测输出

- `tick.q_avail_kvar`, `tick.pf_units/out_units/pf_unit_count`.
- `output.pcs_q_kvar`, `output.has_pcs_q` and
  `iems_node_get_pcs(node)->current_reactive_kvar`.
- Sink source counters (`accepted/rejected/dropped`) and the existing
  `[IEMS-CTRL]` / shadow-gate log lines.

### 验收判据（期望值）

| Case | Expected (spec) | Derivation |
| --- | --- | --- |
| roster 100 kW @ 60 kW, 50 @ 50, one offline 100 | q_avail 80 kvar, 3 units | 3-4-5 triangle; 50-50 -> 0; offline excluded |
| same magnitude charging (-60 kW) | q_avail 80 kvar | p_cur = |p_kw| |
| 100 @ 60 (w 1) + 100 @ 80 (w 2) | q_avail 140; alloc q=200 -> available 140, pct 70.0/100.0, actual 116 | weighted c 80/120, per-unit clamp 100 |
| missing p_max (0) or NaN p_kw | that unit ineligible, q 0 | rule 2 |
| empty roster | q_avail 0, PF arrays NULL/0 | invariant |
| grid q raw 30 x 0.1 | 3 kvar in tick | sample scale (existing test) |
| sink Q +80 then -40 | controller +80 / -40, 0 extra 8005 writes | rule 4, sign unchanged |
| sink P 600 + Q 80 | 8005/exec 500 kW, controller 80 kvar | P contract; Q independent |
| shadow Q 80 | denied, exec 0, 8005 unchanged, controller 0 | rule 5 |
| operator/stale Q | NOT_OWNER / STALE, controller unchanged | rule 5 |

### 非目标

- Real per-PCS telemetry producer, a live PCS roster, and field sign/scale
  confirmation: BLOCKED (no producer is linked; the app passes the empty
  port, so production q_avail stays 0).
- Hardware Q egress: the point table has no Q command tag/register, and the
  feilton/xiankong adapters return -1 from `set_repower`
  (`docs/design/pcs-vendor-capabilities.md` §2-§5). Q stops at the PCS
  controller; per-PCS Q percentage dispatch is BLOCKED.
- No Q sink deadband or Q ramp is invented: the sink applies each Q-only
  command as-is; the PF command module owns clip/ramp.

## G2 capability startup wiring (gap closure, 2026-12-12)

Scope: close the in-repo gap "old/shadow/new has no startup wiring; the state is
only a caller parameter". The real v3-authoritative `old` run and the automatic
bench switch stay BLOCKED (see gate.md). Source anchor for the state semantics:
G5 `tools/migration/switch/run_switch.py` `build_launch()`/`_dispatch()`.

### 业务规则（输入 → 输出）

1. Config source. `EDGE_CONFIG_DIR/launch.json` is the G5 launch artifact
   (`"schema": "iems-g5-launch/v1"`). Its `capabilities` object maps a
   capability id to an entry whose `state` is required and exactly `old`,
   `shadow` or `new`. The G5-derived fields (`authority`,
   `old_write_enable`, `new_write_enable`, `new_read_only`), when present, must
   agree with `state`; a disagreeing field is an invalid config. Unknown keys at
   the root and in a capability entry are rejected. A missing file (or unset
   `EDGE_CONFIG_DIR`) means every capability is `old`; a present but invalid
   file aborts boot (the process does not fall back to a half-parsed state).
2. Startup selection. `iems_app_assemble` reads the file once, before the node
   and the execution port are created. Every capability not listed is `old`.
   There is no runtime per-command state argument on the control path.
3. Control gate. Downlink control is gated by the `pcs_control` capability:
   only `new` leaves it open. `old` and `shadow` deny at the aggregate root and
   at the execution port: zero execution writes, the 8005 shadow value
   unchanged. `IEMS_SHADOW_MODE=1` remains an independent hard gate.
4. Coverage. The startup states are counted per capability
   (`old_count`/`shadow_count`/`new_count`); the counter is the same
   `iems_capability_coverage` used by the point coverage rule.

### 不变量（任何时刻必须成立）

- A missing or unset config never opens downlink control.
- An invalid launch config aborts boot; no capability state is guessed.
- The control gate value is fixed at startup; a command cannot pass a different
  state as an argument.
- In `old` and `shadow` a control write returns `IEMS_WRITE_DENIED_SHADOW` and
  the execution port is not called; in `new` exactly one execution write is
  issued for one accepted command.

### 可观测输出

- `IEMS capability start: pcs_control=<state> control=<enabled|denied>
  coverage new=<n>/<total> (old <n> shadow <n>)` boot log line.
- `iems_app_get_capability_state(app, id)` and
  `iems_app_get_capability_coverage(app)`; an unknown id reads as `old`.
- CTest assertions in `test_iems_capability_launch`.

### 验收判据（期望值）

| Case | Expected (spec) | Derivation |
| --- | --- | --- |
| launch.json missing (or config dir unset) | every capability `old`; control denied | rule 1 safe default |
| parse three entries old/shadow/new | matching states; count 3 | rule 1, 4 |
| unknown root key / unknown entry key | load fails, output untouched | rule 1 |
| `state` `NEW`, `new `, `""`, absent | load fails, output untouched | exact literal |
| `state:new` with `new_write_enable:false` | load fails | G5-derived agreement |
| control write with `pcs_control:old` | `IEMS_WRITE_DENIED_SHADOW`, 0 execution writes | rule 3 |
| control write with `pcs_control:shadow` | `IEMS_WRITE_DENIED_SHADOW`, 0 execution writes | rule 3 |
| control write with `pcs_control:new` | rc 0, 1 execution write | rule 3 |
| startup config old/shadow/new | coverage total 3, 1 each | rule 4 |
| unknown capability id | reads `old` | rule 2 |

### ISSUES（spec 未定义，未自行裁决）

1. The route/G2 spec do not name a product-side capability config file. This
   slice consumes the G5 launch artifact `launch.json` because it is the only
   defined per-capability state artifact; if the bench later defines a
   different product input, this mapping must be revisited.
2. The control gate uses the G5 manifest id `pcs_control`. The G2 coverage
   report names its capability `pcs-read`; the spec does not state whether they
   are one switch unit or how the two ids map.
3. `services.new.enabled`, `mode` and `generated_at` are type-checked but not
   consumed. The product binary is already the new service; the switch tool
   owns side selection. A bench that relies on `services.new.enabled=false` to
   stop execution is not honoured by this product input.
4. Other capability ids are parsed and counted but gate nothing; the spec
   defines no product-side path for them in this slice.
5. `old` and `shadow` share the existing typed denial
   `IEMS_WRITE_DENIED_SHADOW`; the spec requires denial, not a distinct code.

## 非目标

- No real v3 double-run, trace replay, first-divergence report or noise
  ledger; those need runnable v3 inputs and are BLOCKED.
- No field PCS, real device inputs or DEC-05 templates (BLOCKED).
- No runtime capability switch: `launch.json` is read once at startup; the G5
  switch/rollback tool remains the only writer of the file.
- No new northbound protocol behavior.
- PF closed-loop reactive availability/units wiring is now in scope (see the
  G2 reactive Q closed loop section above); real PCS telemetry and hardware
  Q egress remain BLOCKED.
