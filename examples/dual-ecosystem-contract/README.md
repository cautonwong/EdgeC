# Dual-ecosystem contract example (Stage 3B)

EdgeC (Linux) and modular-001 (non-Linux firmware) share a point-table
contract and pure-byte codec source. Design record and the full
foundation codec extraction inventory:
`docs/architecture/14-dual-ecosystem-contract.md`.

## Layout

- `points.yaml` — single source of truth (name / type / unit / range /
  scale / access / protocol mapping: Modbus, DL/T 698 OAD, DL/T 645 DI,
  IEC 104 IOA).
- `generated/edgec_points.json` — EdgeC point table.
- `generated/point_table_fw.h` — modular-001 style firmware header
  (`static const` table, zero malloc, only stdint/stdbool/stddef).
- `generated/acceptance_vectors.json` — per-point min/mid/max accept
  and just-outside-range reject vectors.
- `check_consistency.py` — independently parses source + 3 artefacts
  and asserts count/order/type/unit/range/scale/access/addresses align.
- `shared_codec/edge_crc16.h` — first shared component, extracted
  verbatim from `foundation/include/edge_common_types.h`.
- `shared_codec/test_edge_crc16.c` — host known-answer test
  (CRC catalogue check values).
- `shared_codec/crc_probe_foundation.c` — same values via the
  foundation original header; diffed against the shared header.
- `shared_codec/fw_include_probe.c` — modular-001 style inclusion
  probe (no OS headers, caller-owned buffers).
- `run_checks.sh` — one-shot verification (all four gates).

Generator: `tools/point_table/gen_point_table.py`
(`points.yaml --out-dir generated`, `--check` for freshness).
Validation rejects duplicate names, illegal types, bad ranges,
Modbus quantity/width mismatch and register overlap, duplicate
OAD/DI/IOA, unknown keys/protocols. Unit tests:
`tools/point_table/test_gen_point_table.py`.

## Verify

```sh
examples/dual-ecosystem-contract/run_checks.sh
```

modular-001 itself is not modified in this stage; the probe only
proves the artefacts can be included firmware-style
(`-std=c11 -Wall -Wextra -Werror -pedantic`, `nm -u` empty).
