# IEMS field kit (migration)

Tools the field can run with data only, without writing code. Nothing here
starts a real device, changes product code, or talks to `/home/edge` at
runtime. Every tool writes only `/tmp` or the `--out` path you give it.

Status: **Tested (synthetic)**. These tools are not field evidence and no field
item is Verified. Field rows stay BLOCKED until real data/traces are collected
and signed. See `docs/evidence/IEMS-FIELD-KIT/README.md`.

| Tool | Field input | Selftest |
| --- | --- | --- |
| [pcs_probe.py](pcs_probe.md) | Modbus endpoint + address map | mock Modbus TCP + PTY RTU |
| [iec104_port_map_check.py](iec104_port_map_check.md) | control point CSV/JSON or north map | valid/invalid templates |
| [bench_rto.py](bench_rto.md) | master/site host + service timing | `/tmp` stub drill |
| [pki_bootstrap.py](pki_bootstrap.md) | site CN/SAN/hostnames | local CA + negative configs |
| [vendor_trace_capture.md](vendor_trace_capture.md) | 24-adapter trace capture contract | no script (schema + checklist) |

Run everything's self-test:

```sh
cd tools/migration/field
for t in pcs_probe.py iec104_port_map_check.py bench_rto.py pki_bootstrap.py; do
  python3 "$t" --selftest || exit 1
done
```

Common profile/template assets:

- `profiles/feilton.json`, `profiles/xiankong.json`: probe plans from
  `docs/design/pcs-vendor-capabilities.md`; `addr` is null until the field
  supplies the site register map.
- `templates/control_points.csv`: IEC104 control point template.

Requirements: Python 3.10+, OpenSSL 3.x for the PKI tool. No third-party Python
packages.
