# iec104_port_map_check.py

Validate an IEC104 control/point table and convert it to the v3 north map shape
(`iec104_north_map.json`). Input is CSV, a JSON row array, or an existing north
map.

## Template

CSV header (see `templates/control_points.csv`):

```
ca,name,ioa,kind,type,change_report,coefficient
```

`kind`: `point/meas/ctrl/regu` or `RemotePoint/RemoteMeas/RemoteCtrl/RemoteRegu`
(blank infers from IOA). `type`: `bool/int/float`. `change_report`: 0/1.
`coefficient`: finite `> 0`. Japanese/Chinese aliases `遥信/遥测/遥控/遥调` are
accepted.

JSON input accepts a list of row objects, `{"points": [...]}`, a full north map,
or the flat v3 `iec104_config.json` shape (`pts[].pointInfo` as 5-field arrays,
kind inferred from IOA). North maps are validated and rebuilt in canonical
order.

## Validation

Rejects:

- IOA 0 (explicit sentinel-control message for `RemoteCtrl`/`RemoteRegu`);
- duplicate `(ca, ioa)` and duplicate `(ca, name)`;
- IOA outside its kind range: point 1..16384, meas 16385..24576,
  ctrl 24577..25088, regu 25089..65535;
- CA outside 1..65535, unknown kind/type, `change_report` not 0/1,
  non-positive/non-finite coefficient, missing CSV columns.

## Commands

```sh
python3 iec104_port_map_check.py --input site_control_points.csv \
    --out /tmp/iec104_north_map.json
python3 iec104_port_map_check.py --input /tmp/iec104_north_map.json
python3 iec104_port_map_check.py --input points.json --print-map
```

Output map shape: `ver=2`, `server_port=2404` (override with `--server-port`),
`periodReportEnable=0`, `reportInterval=60`, and per-CA `pointInfo` with all four
object arrays. Points are 5-field tuples `[name, "ioa", type, change_report,
coefficient]`; CAs/kinds are sorted by CA then IOA then name.

Exit codes: `0` valid/converted, `2` data error (all errors printed), `3` bad
usage or unreadable file.

## Selftest

`--selftest` covers kind inference/aliases, tuple shape, IOA 0 control, duplicate
IOA/name, each range bound, bad type/coefficient/change_report, JSON template,
north-map round trip, and CLI exit codes.
