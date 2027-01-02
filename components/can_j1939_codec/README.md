# can_j1939_codec (`components/can_j1939_codec`)

Pure C11 CAN classic / SAE J1939 / CANopen (CiA 301) codec component with a
caller-granted fd transport adapter and a restricted zero-heap YAML profile
parser. No heap allocation, no writable globals; constant lookup tables only.

## Headers

- `include/can_j1939_codec.h`
  - Classic CAN frame struct + validation + canonical pack/unpack wire format:
    `[id BE 4B: bit31 extended, bit30 rtr, bit29 reserved=0, bits28..0 id]`,
    `[dlc 1B]`, `[data dlc B]` (exactly `5 + dlc` bytes). For RTR frames `dlc`
    is the requested length and payload bytes are ignored (zeroed on unpack,
    emitted as zero on pack). Truncated, over-long, reserved-bit-set, `dlc > 8`
    and out-of-range identifiers are rejected without touching outputs.
  - J1939 29-bit ID decode/encode (`priority`, `edp`, `dp`, `pf`, `ps`, `sa`,
    derived `pgn`, `pdu1`). EDP=1 is rejected (reserved, fail-closed).
    PDU1 (`pf < 240`) requires the PGN low byte to be zero and carries the
    destination address in `ps`; PDU2 (`pf >= 240`) folds `ps` into the PGN.
    `can_j1939_build_id()` rejects `priority > 7`, EDP=1 and PDU1 PGNs with a
    non-zero low byte; `da` is ignored for PDU2.
  - Signal descriptor table (`can_j1939_signal_desc_t`) and generic
    `can_j1939_decode_table()` / `can_j1939_signal_encode()`.
    Raw all-ones = Not Available, raw all-ones-with-LSB-0 (0xFE for 8-bit,
    0xFFFE for 16-bit) = Error; both are reported via `status` with `value`
    set to 0.0 instead of a numeric value. Encode rejects NaN/Inf, values
    outside `[min_value, max_value]`, and rounded raw values in reserved
    slots.
- `include/can_j1939_tp.h`
  - TP.CM (0xEC00) / TP.DT (0xEB00) builders and parsers with exact layouts
    (`BAM 0x20`, `RTS 0x10`, `CTS 0x11`, `EOM_ACK 0x13`, `ABORT 0xFF`, `DT`).
  - Caller-allocated receiver state machine (`can_j1939_tp_rx_storage_size()`
    / `can_j1939_tp_rx_init_in()`; storage embeds up to 1785 bytes of
    reassembly buffer). Handles BAM and RTS (point-to-point only, RTS to
    0xFF rejected; emits CTS frames and a final EndOfMsgAck), strict in-order
    DT reception (unrelated TP.DT traffic is ignored without disturbing the
    active session), abort, tick/feed timeout and reuse after
    timeout/abort/error. TP message size is strictly 9..1785 bytes (single
    CAN frame messages do not use TP). Misaligned/undersized storage or
    invalid config returns NULL.
  - BAM sender iterator (`can_j1939_tp_bam_tx_*`) and caller-allocated RTS
    sender state machine (`can_j1939_tp_rts_tx_storage_size()/_init_in()`,
    `_next()`, `_feed()`, `_tick()`, `_status()`).
- `include/canopen_codec.h`
  - NMT (COB-ID 0x000, commands 1/2/128/129/130, node 0..127), heartbeat
    (COB-ID 0x700+node, node 1..127, states 0/4/5/127), expedited SDO
    (request 0x600+node / response 0x580+node; upload request 0x40; download
    request 0x2F/0x2B/0x27/0x23; upload response 0x4F/0x4B/0x47/0x43; download
    response 0x60; abort 0x80 + u32 LE abort code). Direction-specific parsers
    reject response frames fed to request decoding and vice versa; frames must
    be standard 11-bit with DLC 8.
  - Mapping-table-driven PDO encode/decode over any of TPDO1-4
    (0x180/0x280/0x380/0x480 + node) and RPDO1-4
    (0x200/0x300/0x400/0x500 + node), little-endian bit packing, overlap
    rejection and NaN/range validation.
- `include/can_j1939_transport.h`
  - Local 16-byte SocketCAN frame layout matching Linux `struct can_frame`
    plus pure conversions (reject ERR frames, len > 8, reserved bits,
    `len8_dlc != 0`, nonzero pad/res0).
  - `can_transport_t` transport: never opens/connects/sockets/binds/setsockopt;
    only `fstat`/`poll`/`read`/`write`/`close` on a caller-granted fd.
    `can_transport_init()` rejects regular files and directories, accepts
    sockets/char devices, takes fd ownership only on success; failed init does
    not own the fd. `can_transport_close()` closes an owned fd and is
    idempotent. Read/write use `poll` with a caller timeout, retry EINTR, fail
    closed on short reads/writes (marking `link_down`), and track
    tx/rx frames, timeouts and errors.
- `include/can_j1939_profile.h`
  - Line-oriented YAML subset parser for device profiles (`signals:`,
    `pdo_mappings:`) and edge point mappings (`points:`). Grammar: comments
    `#` outside double quotes; top-level `key: value` at indent 0; sections
    `name:` at indent 0; list items `- key: value` at indent 2 with follow-up
    fields at indent 4; strings unquoted or `"..."` (no escapes); tabs rejected.
    Unknown/duplicate keys, NaN/Inf values, invalid descriptors, duplicate
    names/handles and malformed indentation are rejected. On error the output
    struct is zeroed. Strings live inside the caller-allocated struct.

## Built-in J1939-71 signal table (deliberately partial)

The built-in table covers **only** the following 6 PGNs and the signals listed
below; it is not a full J1939-71 database. 1-based J1939 byte numbers are noted
in the source comments; descriptor offsets are 0-based.

| PGN | Signal | Bytes | Scaling | Offset | Unit |
| --- | --- | --- | --- | --- | --- |
| EEC1 61444 (0xF004) | `engine_speed` | 4-5 LE u16 | 0.125 | 0 | rpm |
| EEC1 | `actual_torque` | 3 | 1 | -125 | % |
| EEC1 | `demanded_torque` | 2 | 1 | -125 | % |
| ET1 65262 (0xFEEE) | `coolant_temp` | 1 | 1 | -40 | degC |
| ET1 | `oil_temp` | 3-4 LE u16 | 0.03125 | -273 | degC |
| LFE 65266 (0xFEF2) | `fuel_rate` | 1-2 LE u16 | 0.05 | 0 | L/h |
| LFE | `throttle_position` | 7 | 0.4 | 0 | % |
| EFL/P1 65263 (0xFEEF) | `oil_pressure` | 4 | 4 | 0 | kPa |
| EFL/P1 | `coolant_level` | 8 | 0.4 | 0 | % |
| IC1 65270 (0xFEF6) | `boost_pressure` | 2 | 2 | 0 | kPa |
| IC1 | `intake_temp` | 3 | 1 | -40 | degC |
| CCVS 65265 (0xFEF1) | `vehicle_speed` | 2-3 LE u16 | 1/256 | 0 | km/h |

## Profiles

`profiles/agri_engine.yaml` (J1939 SA 0, CANopen node 1) and
`profiles/marine_engine.yaml` (J1939 SA 0x2E, CANopen node 2) share one schema
and exercise different signal subsets and PDO windows; adding another device
only requires a new YAML file, no C changes.
`profiles/edge_point_mapping.yaml` maps the built-in signal names to
`engine.*` semantic IDs in the `edge_point_mapping` style.

## Limitations

- Built-in signal table is the 6-PGN subset above, not full J1939-71.
- Transport is tested against `socketpair(AF_UNIX, SOCK_DGRAM)` loopback only;
  it has not been validated on real SocketCAN hardware/kernel interfaces.
- CANopen coverage is limited to the listed NMT/heartbeat/expedited SDO/PDO
  features; segmented/block SDO and NMT error control beyond heartbeat are out
  of scope.
- Profile parser supports only the restricted YAML subset documented above.
