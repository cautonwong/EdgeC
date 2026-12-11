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

## 非目标

- No real v3 double-run, trace replay, first-divergence report or noise
  ledger; those need runnable v3 inputs and are BLOCKED.
- No field PCS, real device inputs or DEC-05 templates (BLOCKED).
- No startup wiring of old/new: this slice adds the tested state primitive and
  coverage report, not the run_switch bench.
- No PF closed-loop reactive availability/units wiring (`q_avail_kvar` stays
  0 in the observe tick); the PF decision/strategy cores are audited, not
  re-wired.
- No new northbound protocol behavior.
