# pcs_probe.py

Modbus read/write probe for the feilton and xiankong PCS adapters. The probe
plan comes from the tag/magic-value table in
`docs/design/pcs-vendor-capabilities.md`; Modbus addresses are not in the
repository, so the field supplies them.

Read-only by default. Writes need both `--allow-write` and `--enable TAG`.

## Inputs

Address map JSON (`--addresses`), either flat or wrapped:

```json
{
  "SetPwrMode": 40001,
  "WrtActPowSet": {"addr": 40010, "scale": 0.1, "unit": "kW"},
  "Start": 40020
}
```

`addr` is the 0-based protocol address used in the PDU (not the 40001-style
document number). `type` is `u16/s16/u32/s32/f32`; multi-register values use
`word_order` `big` (default) or `little`. `scale` follows decode
`engineering = raw * scale`; writes divide by it.

Endpoint flags override the profile: `--host --port` (TCP) or `--serial --baud`
(RTU), plus `--unit-id --timeout`.

## Commands

```sh
# Read-only, JSON to stdout and a file
python3 pcs_probe.py --profile profiles/feilton.json \
    --addresses /tmp/feilton_addr.json --host 192.0.2.10 --port 502 \
    --out /tmp/feilton-probe.json

# Show the resolved plan without I/O
python3 pcs_probe.py --profile profiles/xiankong.json --list

# One armed write; read probes still run
python3 pcs_probe.py --profile profiles/xiankong.json \
    --addresses /tmp/xiankong_addr.json --serial /dev/ttyUSB0 --baud 9600 \
    --allow-write --enable ActPowSet --value power=50 \
    --out /tmp/xiankong-write.json
```

Writes are executed in profile order. Every armed write's argument and encoded
range is validated before the first I/O, so a typo cannot leave a
half-executed sequence. Arming `Start`/`Stop` sends the documented magic
values; do that only with a site permit.

## Output

`iems-pcs-probe/v1` JSON: target, UTC start/finish, `readings[]` (tag, fc, addr,
type, scale, unit, raw words, raw value, scaled value, known-value label,
`expected`, `match`), `writes[]` (input value, words, echo check), and
`errors[]`. Top-level `status` is `collected`, `collected-with-findings` or
`incomplete`; it never claims Verified.

Exit codes: `0` no errors and no mismatch, `1` I/O errors or expected-value
mismatches (report still printed), `2` bad profile/data, `3` bad usage.

## Selftest

`--selftest` starts a local Modbus TCP mock and a PTY RTU mock. It covers:
register decode/encode (s16/s32/f32, scale, word order), CRC, read-only skip,
armed writes and echo, Modbus exception responses, unknown/closed endpoint,
missing addresses, and profile validation. No serial device or network peer
outside localhost is used.
