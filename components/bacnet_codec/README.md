# bacnet-codec

Pure C11 BACnet service-subset codec, table-driven object model, server
dispatch and MS/TP frame codec. Zero heap, no mutable globals, caller-allocated
state (`bacnet_codec_storage_size` / `bacnet_codec_create_in`).

## Honest scope (subset, not a certified stack)

- **Service subset only.** Application tags 0..12, BVLL functions
  0x0A/0x0B/0x04, NPDU header parse/skip, APDU header types 0..7, and services:
  Who-Is, I-Am, ReadProperty, WriteProperty, ReadPropertyMultiple,
  SubscribeCOV, Confirmed/Unconfirmed COV notification. Everything else is
  rejected fail-closed with `BACNET_ERR_UNSUPPORTED`, Reject or Abort as the
  wire protocol requires.
- **NOT BTL certified** and not a complete BACnet implementation.
- **No BBMD / foreign-device registration** (Forwarded-NPDU is decoded and
  encoded as a wire frame only; no broadcast distribution table).
- **No segmentation reassembly.** Segmented confirmed requests are answered
  with Abort (segmentation-not-supported); segmented ComplexACK is parsed as a
  header only and service decode returns `BACNET_ERR_UNSUPPORTED`.
- **No BACnet/SC.**
- **MS/TP is a frame codec only.** Preamble, header CRC8, data CRC16, frame
  types and a preamble resync helper are implemented. There is **no
  token-passing / master state machine**, no polling, no retry timers.
  CRCs follow ASHRAE 135 Annex G: header CRC-8 is reflected (LSB-first)
  polynomial 0x81, init 0xFF, xorout 0xFF (`crc8(00 05 04 00 00) == 0x37`);
  data CRC-16 is reflected polynomial 0x8408, init 0xFFFF, xorout 0xFFFF
  (`crc16(01 00 10 08) == 0xF9BC`). `bacnet_mstp_crc16()` returns the
  unswapped value 0xF9BC; on the wire it is sent little-endian as `BC F9`
  (low byte first), and decode reassembles little-endian before comparing.
- WriteProperty supports one application value with matching scalar type
  (Boolean/Unsigned/Signed/Real/Double/Enumerated) on writable table rows;
  priority 1..16 is accepted and ignored (no priority array). Array writes,
  strings, bit strings and object identifiers are rejected.
- ReadPropertyMultiple decode is flat; ACK encode/decode is grouped by
  consecutive object identifiers. Encode supports one or more values per
  property; decode stores the first value plus a value count.
- The fd adapter (`src/bacnet_fd.c`) never opens, connects, binds, listens,
  sets socket options or closes descriptors. The caller/granter owns the fd.

## Layout

- `include/bacnet_codec.h` — public API and error/constant definitions.
- `src/bacnet_codec.c` — tags, value codec, skip, BVLL, NPDU, APDU, services,
  object model templates, dispatch and COV subscription state.
- `src/bacnet_fd.c` — POSIX fd adapter for granted UDP/serial descriptors.
- `profiles/` — YAML `edge_point_mapping` profiles (no C per device).
- `tests/test_bacnet_codec.c`, `fuzz/fuzz_bacnet.c` — tests and fuzzing.

Error codes use the standard BACnet error-code enumeration values (for example
unknown-object = 31, unknown-property = 32, write-access-denied = 40,
invalid-array-index = 42, cov-subscription-failed = 43,
datatype-not-supported = 47); only codes listed in the header are used.

Decoded string/octet/bit-string values and NPDU/MSTP payload views point into
the input buffer and are valid only while that buffer is alive. The object
table and property arrays are caller-owned and must outlive the codec state.
