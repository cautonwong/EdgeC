# CAN / J1939 / CANopen fuzz seed corpus

Each `.bin` file is one seed record: byte 0 is a type tag, bytes 1..N are the
payload. The fuzz harness validates the tag, strips it, and mutates the
payload before feeding all decoder entry points.

| Tag | Meaning | Payload format |
| --- | --- | --- |
| `0x01` | Classic CAN frame | `can_frame_pack()` wire format: 4-byte big-endian header (bit31 extended, bit30 rtr, bits28..0 id), 1-byte dlc, `dlc` data bytes |
| `0x02` | J1939 29-bit identifier | 4-byte little-endian `uint32_t` id |
| `0x03` | CANopen classic frame | Same classic CAN wire format as `0x01` |
| `0x04` | TP.CM/TP.DT sequence | Concatenated 13-byte classic CAN wire frames (8-byte DLC); each frame is a TP frame |
| `0x05` | SocketCAN frame | 16-byte Linux `struct can_frame` layout (u32 LE `can_id`, dlc, pad, res0, len8_dlc, data[8]) |
| `0x06` | Device profile YAML | UTF-8 text accepted by the restricted YAML subset parser |

Seeds:

- `eec1_frame.bin` — EEC1 (`0x0CF00400`) with 1500 rpm, 50 % actual torque,
  40 % demanded torque.
- `et1_frame.bin` — ET1 (`0x18FEEE00`) with 90 degC coolant, 100 degC oil.
- `j1939_id.bin` — EEC1 29-bit identifier.
- `tp_bam_sequence.bin` — BAM CM plus two DT frames carrying 10 bytes.
- `tp_rts.bin` — RTS session header to SA `0x10`.
- `canopen_sdo.bin` — expedited SDO download request (node 1, index 0x1000).
- `heartbeat.bin` — heartbeat node 2, operational state 5.
- `nmt.bin` — NMT start node 5.
- `profile_sample.bin` — minimal valid device profile.
- `socketcan_frame.bin` — SocketCAN encoding of the EEC1 vector frame.
