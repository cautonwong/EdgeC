#!/usr/bin/env python3
"""Validate an IEC104 control/point template and convert it to a north map.

Input is either a CSV/JSON template of rows
(``ca,name,ioa,kind,type,change_report,coefficient``), the flat v3
``iec104_config.json`` shape, or an existing v3 ``iec104_north_map.json``.
Validation rejects IOA 0 control points, duplicate (CA, IOA) and duplicate
names, IOAs outside the protocol ranges from
``docs/design/iec104-point-table.md``, bad types and bad coefficients.

Conversion emits the v3 runtime shape: ``pts[].pointInfo[]`` with
RemotePoint/RemoteMeas/RemoteCtrl/RemoteRegu object arrays and 5-field point
tuples, as produced by ``src/automatic_north/iec104_create.c:274-301``.

This tool only reads the input and writes the output file given with ``--out``
(or stdout). It never talks to a device.

Usage:
  python3 iec104_port_map_check.py --input site_control_points.csv --out north.json
  python3 iec104_port_map_check.py --input iec104_north_map.json
  python3 iec104_port_map_check.py --selftest
"""

from __future__ import annotations

import argparse
import contextlib
import csv
import io
import json
import math
import shutil
import sys
import tempfile
from pathlib import Path

SCHEMA = "iems-iec104-port-map-check/v1"
KIND_ORDER = ("RemotePoint", "RemoteMeas", "RemoteCtrl", "RemoteRegu")
# Ranges from docs/design/iec104-point-table.md §3 and iec104_create.c:64-67.
RANGES = {
    "RemotePoint": (1, 16384),
    "RemoteMeas": (16385, 24576),
    "RemoteCtrl": (24577, 25088),
    "RemoteRegu": (25089, 65535),
}
KIND_ALIASES = {
    "point": "RemotePoint", "rp": "RemotePoint", "remotepoint": "RemotePoint",
    "遥信": "RemotePoint", "sig": "RemotePoint",
    "meas": "RemoteMeas", "measurement": "RemoteMeas", "rm": "RemoteMeas",
    "remotemeas": "RemoteMeas", "遥测": "RemoteMeas",
    "ctrl": "RemoteCtrl", "control": "RemoteCtrl", "rc": "RemoteCtrl",
    "remotectrl": "RemoteCtrl", "遥控": "RemoteCtrl",
    "regu": "RemoteRegu", "regulate": "RemoteRegu", "rr": "RemoteRegu",
    "remoteregu": "RemoteRegu", "遥调": "RemoteRegu",
}
CONTROL_KINDS = ("RemoteCtrl", "RemoteRegu")
TYPES = ("bool", "int", "float")
REQUIRED = ("ca", "name", "ioa", "kind", "type", "change_report", "coefficient")


class DataError(Exception):
    """Malformed or invalid point data (exit 2)."""


class UsageError(Exception):
    """Bad invocation (exit 3)."""


def normalize_kind(text: str | None) -> str | None:
    if text is None:
        return None
    key = str(text).strip().lower().replace("_", "").replace("-", "")
    return KIND_ALIASES.get(key)


def infer_kind(ioa: int) -> str | None:
    for kind, (low, high) in RANGES.items():
        if low <= ioa <= high:
            return kind
    return None


def _int_field(value, field: str, errors: list[str], where: str) -> int | None:
    if isinstance(value, bool):
        errors.append(f"{where}: {field} must be an integer, not bool")
        return None
    if isinstance(value, int):
        return value
    text = str(value).strip() if value is not None else ""
    try:
        return int(text, 10)
    except ValueError:
        errors.append(f"{where}: {field} {value!r} is not an integer")
        return None


def _float_field(value, field: str, errors: list[str], where: str) -> float | None:
    try:
        number = float(value)
    except (TypeError, ValueError):
        errors.append(f"{where}: {field} {value!r} is not a number")
        return None
    if not math.isfinite(number):
        errors.append(f"{where}: {field} must be finite")
        return None
    return number


def normalize_row(raw: dict, where: str) -> tuple[dict | None, list[str]]:
    errors: list[str] = []
    if not isinstance(raw, dict):
        return None, [f"{where}: row must be an object"]
    ca = _int_field(raw.get("ca"), "ca", errors, where)
    if ca is not None and not 1 <= ca <= 65535:
        errors.append(f"{where}: ca {ca} outside 1..65535")
    name = str(raw.get("name", "")).strip()
    if not name:
        errors.append(f"{where}: name is empty")
    ioa = _int_field(raw.get("ioa"), "ioa", errors, where)
    kind_text = raw.get("kind")
    kind = normalize_kind(kind_text)
    if kind is None and (kind_text is None or str(kind_text).strip() == ""):
        kind = infer_kind(ioa) if ioa is not None else None
        if kind is None and ioa is not None:
            errors.append(f"{where}: cannot infer kind for IOA {ioa}")
    elif kind is None:
        errors.append(f"{where}: unknown kind {kind_text!r} (use point/meas/ctrl/regu)")
    data_type = str(raw.get("type", "")).strip().lower()
    if data_type not in TYPES:
        errors.append(f"{where}: type {raw.get('type')!r} must be one of {TYPES}")
    change = _int_field(raw.get("change_report"), "change_report", errors, where)
    if change is not None and change not in (0, 1):
        errors.append(f"{where}: change_report must be 0 or 1")
    coefficient = _float_field(raw.get("coefficient"), "coefficient", errors, where)
    if coefficient is not None and coefficient <= 0:
        errors.append(f"{where}: coefficient must be > 0")
    if ioa is not None:
        if ioa < 0 or ioa > 65535:
            errors.append(f"{where}: IOA {ioa} outside 0..65535")
        elif kind is not None:
            if kind in CONTROL_KINDS and ioa == 0:
                errors.append(f"{where}: IOA 0 is not a valid control point (sentinel row)")
            low, high = RANGES[kind]
            if not low <= ioa <= high:
                errors.append(f"{where}: IOA {ioa} outside {kind} range {low}..{high}")
    if errors:
        return None, errors
    return {
        "ca": ca, "name": name, "ioa": ioa, "kind": kind, "type": data_type,
        "change_report": change, "coefficient": coefficient,
    }, []


def validate_rows(raw_rows: list[dict]) -> tuple[list[dict], list[str], list[str]]:
    errors: list[str] = []
    rows: list[dict] = []
    for index, raw in enumerate(raw_rows, 1):
        row, row_errors = normalize_row(raw, f"row {index}")
        errors.extend(row_errors)
        if row is not None:
            rows.append(row)
    seen: dict[tuple[int, int], str] = {}
    names: dict[tuple[int, str], int] = {}
    for row in rows:
        key = (row["ca"], row["ioa"])
        if key in seen:
            errors.append(f"CA {row['ca']}: duplicate IOA {row['ioa']} "
                          f"({seen[key]} and {row['name']})")
        else:
            seen[key] = row["name"]
        name_key = (row["ca"], row["name"])
        if name_key in names:
            errors.append(f"CA {row['ca']}: duplicate name {row['name']!r}")
        else:
            names[name_key] = row["ioa"]
    warnings: list[str] = []
    for kind in CONTROL_KINDS:
        controls = [row for row in rows if row["kind"] == kind]
        if not controls:
            warnings.append(f"no {kind} points in the input")
    return rows, errors, warnings


def rows_from_north_map(doc: dict) -> list[dict]:
    """Read a north map (dict pointInfo entries) or a flat v3 config (list entries)."""
    if not isinstance(doc, dict) or not isinstance(doc.get("pts"), list):
        raise DataError("north map has no pts array")
    rows: list[dict] = []
    for block_index, block in enumerate(doc["pts"]):
        if not isinstance(block, dict) or not isinstance(block.get("pointInfo"), list):
            raise DataError(f"pts[{block_index}] has no pointInfo array")
        ca = block.get("commonAddr")
        for entry in block["pointInfo"]:
            if isinstance(entry, list):
                if len(entry) < 5:
                    raise DataError(f"pts[{block_index}]: flat point is not a 5-field array")
                rows.append({
                    "ca": ca, "name": entry[0], "ioa": entry[1], "kind": "",
                    "type": entry[2], "change_report": entry[3], "coefficient": entry[4],
                })
                continue
            if not isinstance(entry, dict) or not isinstance(entry.get("points"), list):
                raise DataError(f"pts[{block_index}].pointInfo entry has no points array")
            kind = normalize_kind(entry.get("type"))
            if kind is None:
                raise DataError(f"pts[{block_index}]: unknown pointInfo type {entry.get('type')!r}")
            for item in entry["points"]:
                if not isinstance(item, list) or len(item) < 5:
                    raise DataError(f"pts[{block_index}].{kind}: point is not a 5-field array")
                rows.append({
                    "ca": ca, "name": item[0], "ioa": item[1], "kind": kind,
                    "type": item[2], "change_report": item[3], "coefficient": item[4],
                })
    return rows


def load_rows(path: Path) -> list[dict]:
    try:
        text = path.read_text(encoding="utf-8-sig")
    except OSError as exc:
        raise UsageError(f"cannot read {path}: {exc}") from exc
    if path.suffix.lower() == ".csv":
        lines = [line for line in text.splitlines()
                 if line.strip() and not line.lstrip().startswith("#")]
        if not lines:
            raise DataError(f"{path}: empty CSV")
        reader = list(csv.reader(lines))
        header = [cell.strip() for cell in reader[0]]
        missing = [column for column in REQUIRED if column not in header]
        if missing:
            raise DataError(f"{path}: missing CSV column(s): {', '.join(missing)}")
        rows = []
        for record in reader[1:]:
            row = {column: (record[index] if index < len(record) else "")
                   for index, column in enumerate(header)}
            rows.append(row)
        return rows
    try:
        doc = json.loads(text)
    except ValueError as exc:
        raise DataError(f"{path}: invalid JSON: {exc}") from exc
    if isinstance(doc, list):
        return doc
    if isinstance(doc, dict) and isinstance(doc.get("points"), list):
        return doc["points"]
    return rows_from_north_map(doc)


def build_north_map(rows: list[dict], server_port: int = 2404) -> dict:
    by_ca: dict[int, dict[str, list[dict]]] = {}
    for row in rows:
        by_ca.setdefault(row["ca"], {kind: [] for kind in KIND_ORDER})[row["kind"]].append(row)
    pts = []
    for ca in sorted(by_ca):
        point_info = []
        for kind in KIND_ORDER:
            points = sorted(by_ca[ca][kind], key=lambda row: (row["ioa"], row["name"]))
            point_info.append({
                "type": kind,
                "points": [[row["name"], str(row["ioa"]), row["type"],
                            row["change_report"], row["coefficient"]]
                           for row in points],
            })
        pts.append({"commonAddr": ca, "pointInfo": point_info})
    return {
        "ver": 2,
        "server_port": server_port,
        "periodReportEnable": 0,
        "reportInterval": 60,
        "pts": pts,
    }


def summarize(rows: list[dict]) -> dict:
    counts = {kind: 0 for kind in KIND_ORDER}
    for row in rows:
        counts[row["kind"]] += 1
    controls = [row for row in rows if row["kind"] in CONTROL_KINDS]
    return {
        "schema": SCHEMA,
        "ok": True,
        "points": len(rows),
        "cas": sorted({row["ca"] for row in rows}),
        "counts": counts,
        "control_points": len(controls),
        "control_ioa_min": min((row["ioa"] for row in controls), default=None),
        "control_ioa_max": max((row["ioa"] for row in controls), default=None),
    }


def check_file(path: Path, server_port: int = 2404) -> tuple[dict, dict | None, list[str]]:
    raw_rows = load_rows(path)
    rows, errors, warnings = validate_rows(raw_rows)
    summary = summarize(rows) if rows else {"schema": SCHEMA, "ok": False, "points": 0}
    summary["errors"] = errors
    if errors:
        summary["ok"] = False
    return summary, build_north_map(rows, server_port) if rows and not errors else None, warnings


# --------------------------------------------------------------------------
# selftest
# --------------------------------------------------------------------------

GOOD_CSV = """\
# IEC104 template selftest
ca,name,ioa,kind,type,change_report,coefficient
1,A.sig,1,point,bool,1,1.0
1,A.meas,16385,meas,int,1,0.1

1,A.ctrl,24577,ctrl,bool,1,1.0
1,A.regu,25089,regu,float,1,2.5
2,B.ctrl,25088,RemoteCtrl,bool,0,1.0
"""


def _check_errors(text: str, *needles: str) -> list[str]:
    rows, errors, _warnings = validate_rows(load_rows_text(text))
    for needle in needles:
        if not any(needle in error for error in errors):
            return errors or [f"no error matching {needle!r}"]
    return []


def load_rows_text(text: str) -> list[dict]:
    with tempfile.NamedTemporaryFile("w", suffix=".csv", encoding="utf-8",
                                     delete=False) as handle:
        handle.write(text)
        name = handle.name
    try:
        return load_rows(Path(name))
    finally:
        Path(name).unlink(missing_ok=True)


def run_selftest() -> int:
    checks: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str = "") -> None:
        checks.append((name, ok, detail))

    rows, errors, warnings = validate_rows(load_rows_text(GOOD_CSV))
    check("good CSV validates", not errors, "; ".join(errors))
    check("good CSV row count", len(rows) == 5)
    check("kinds inferred/normalized",
          [row["kind"] for row in rows] ==
          ["RemotePoint", "RemoteMeas", "RemoteCtrl", "RemoteRegu", "RemoteCtrl"])
    north = build_north_map(rows)
    check("north map version", north["ver"] == 2 and north["server_port"] == 2404)
    check("north map two CAs", [block["commonAddr"] for block in north["pts"]] == [1, 2])
    check("north map four arrays per CA",
          all([entry["type"] for entry in block["pointInfo"]] == list(KIND_ORDER)
              for block in north["pts"]))
    tuple_point = north["pts"][0]["pointInfo"][2]["points"][0]
    check("north map tuple shape",
          tuple_point == ["A.ctrl", "24577", "bool", 1, 1.0], repr(tuple_point))

    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.ctrl0,0,ctrl,bool,1,1.0\n", "IOA 0", "outside RemoteCtrl range")
    check("IOA 0 control rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.dup,24577,ctrl,bool,1,1.0\n1,B.dup,24577,ctrl,bool,1,1.0\n",
        "duplicate IOA 24577")
    check("duplicate IOA rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.ctrl,25089,ctrl,bool,1,1.0\n", "outside RemoteCtrl range")
    check("control IOA out of range rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.regu,24577,regu,float,1,1.0\n", "outside RemoteRegu range")
    check("regu IOA out of range rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.dup,1,point,bool,1,1.0\n1,A.dup,2,point,bool,1,1.0\n",
        "duplicate name")
    check("duplicate name rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.x,1,point,string,1,1.0\n", "must be one of")
    check("bad type rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.x,1,point,bool,1,0\n", "coefficient must be > 0")
    check("zero coefficient rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.x,1,point,bool,2,1.0\n", "change_report must be 0 or 1")
    check("change_report rejected", not bad, "; ".join(bad))
    bad = _check_errors(
        "ca,name,ioa,kind,type,change_report,coefficient\n"
        "1,A.x,70000,,bool,1,1.0\n", "cannot infer kind")
    check("missing kind outside ranges rejected", not bad, "; ".join(bad))

    # JSON template, north-map round trip, and CLI exit codes.
    with tempfile.TemporaryDirectory(prefix="iec104_field_selftest_") as tmp:
        tmp_path = Path(tmp)
        csv_path = tmp_path / "points.csv"
        csv_path.write_text(GOOD_CSV, encoding="utf-8")
        summary, north, warnings = check_file(csv_path)
        check("check_file ok", summary["ok"] and north is not None, str(summary["errors"]))
        check("control count", summary["control_points"] == 3)

        map_path = tmp_path / "north.json"
        map_path.write_text(json.dumps(north, ensure_ascii=False), encoding="utf-8")
        round_rows, round_errors, _ = validate_rows(load_rows(map_path))
        check("north map round trip", not round_errors and len(round_rows) == 5,
              "; ".join(round_errors))

        flat_path = tmp_path / "flat_iec104_config.json"
        flat_path.write_text(json.dumps({"ver": 2, "pts": [
            {"commonAddr": 4, "pointInfo": [
                ["D.sig", "1", "bool", 1, 1.0],
                ["D.ctrl", "24590", "bool", 1, 1.0],
            ]},
        ]}), encoding="utf-8")
        flat_rows, flat_errors, _ = validate_rows(load_rows(flat_path))
        check("flat v3 config accepted", not flat_errors and len(flat_rows) == 2,
              "; ".join(flat_errors))
        check("flat kinds inferred",
              [row["kind"] for row in flat_rows] == ["RemotePoint", "RemoteCtrl"])

        json_path = tmp_path / "points.json"
        json_path.write_text(json.dumps([
            {"ca": "3", "name": "C.ctrl", "ioa": "24580", "kind": "ctrl",
             "type": "bool", "change_report": "1", "coefficient": "1.0"},
        ]), encoding="utf-8")
        json_summary, json_map, _ = check_file(json_path)
        check("JSON row template", json_summary["ok"] and json_map is not None)
        check("JSON ioa normalized",
              json_map["pts"][0]["pointInfo"][2]["points"][0][1] == "24580")

        bad_csv = tmp_path / "bad.csv"
        bad_csv.write_text("ca,name,ioa\n1,A,0\n", encoding="utf-8")
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            code = main(["--input", str(bad_csv)])
        check("CLI missing column rc=2", code == 2, f"rc={code}")
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            code = main(["--input", str(tmp_path / "absent.csv")])
        check("CLI missing file rc=3", code == 3, f"rc={code}")
        out = tmp_path / "out.json"
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            code = main(["--input", str(csv_path), "--out", str(out)])
        check("CLI convert rc=0", code == 0 and out.is_file(), f"rc={code}")
        if out.is_file():
            written = json.loads(out.read_text(encoding="utf-8"))
            check("CLI output matches builder", written == north)

    passed = sum(1 for _, ok, _ in checks if ok)
    for name, ok, detail in checks:
        suffix = f" ({detail})" if detail and not ok else ""
        print(f"{'PASS' if ok else 'FAIL'} {name}{suffix}")
    print(f"selftest {passed}/{len(checks)} ok")
    return 0 if passed == len(checks) else 1


class Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        self.print_usage(sys.stderr)
        print(f"FAIL {message}", file=sys.stderr)
        raise SystemExit(3)


def build_parser() -> argparse.ArgumentParser:
    parser = Parser(description="IEC104 control point template validator/converter")
    parser.add_argument("--input", type=Path, help="CSV/JSON template or north map")
    parser.add_argument("--out", type=Path, help="write the generated north map here")
    parser.add_argument("--print-map", action="store_true", help="print the north map")
    parser.add_argument("--server-port", type=int, default=2404)
    parser.add_argument("--selftest", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.selftest:
        if args.input or args.out:
            print("FAIL --selftest takes no other mode", file=sys.stderr)
            return 3
        return run_selftest()
    if args.input is None:
        print("FAIL --input is required", file=sys.stderr)
        return 3
    try:
        summary, north, warnings = check_file(args.input, args.server_port)
    except UsageError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 3
    except DataError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 2
    for warning in warnings:
        print(f"WARN {warning}", file=sys.stderr)
    if not summary["ok"]:
        print(json.dumps(summary, ensure_ascii=False, indent=2))
        for error in summary["errors"]:
            print(f"FAIL {error}", file=sys.stderr)
        return 2
    if args.print_map:
        print(json.dumps(north, ensure_ascii=False, indent=2))
    else:
        print(json.dumps(summary, ensure_ascii=False, indent=2))
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(north, ensure_ascii=False, indent=2) + "\n",
                            encoding="utf-8")
        print(f"wrote {args.out}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
