# Dual-ecosystem contract example (scheme B)

EdgeC (Linux) and modular-001 (non-Linux firmware) share object
semantics and pure-byte codec source. Design record:
`docs/architecture/14-dual-ecosystem-contract.md`.

Scheme B (Stage 3 review decision): point tables have exactly one
source -- hx (cautonwong/eureka) + `kind: edge_point_mapping`, the
schema targets already consume. The Stage 3 gen_point_table.py（已删除）
dialect and its zero-consumer artefacts were retired; do not revive
a second point-table format. The semantic dict
(`catalog/semantic-dict/`) is the object-semantics source
(中文名/单位/量程); firmware aligns to dict IDs only.

## Layout

- `fw_dict_ids.json` — dict IDs the firmware side aligns to.
- `check_dict_ids.py` — CI gate: every declared ID must exist in
  `catalog/semantic-dict/dict.json` (`--self-test` mutation check).
- `foundation/include/edge_crc16.h` — first shared component, single
  source of truth; production code reaches it via
  `edge_common_types.h`, firmware includes the same file.
- `shared_codec/test_edge_crc16.c` — host known-answer test
  (CRC catalogue check values).
- `shared_codec/crc_probe_foundation.c` — same values via the
  production header path; diffed against the direct include.
- `shared_codec/fw_include_probe.c` — modular-001 style inclusion
  probe (no OS headers, caller-owned buffers, dict-ID table).
- `run_checks.sh` — one-shot verification (also wired into CI).

## Verify

```sh
examples/dual-ecosystem-contract/run_checks.sh
```

modular-001 itself is not modified in this stage; the probe only
proves the shared header can be included firmware-style
(`-std=c11 -Wall -Wextra -Werror -pedantic`, `nm -u` empty).
