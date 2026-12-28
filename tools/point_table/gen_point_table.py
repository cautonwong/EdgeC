#!/usr/bin/env python3
"""Dual-ecosystem point-table generator (Stage 3B contract).

One YAML source of truth (point name / type / unit / range / scale /
access / protocol mapping) generates three artefacts that must never
drift apart:

  1. ``edgec_points.json``        -- EdgeC (Linux) point table.
  2. ``point_table_fw.h``         -- modular-001 style firmware header:
                                     ``static const`` table, zero malloc,
                                     only <stdint.h>/<stdbool.h>/<stddef.h>.
  3. ``acceptance_vectors.json``  -- acceptance test vectors (min / max /
                                     mid accepted, just-outside rejected).

Usage:
    gen_point_table.py <points.yaml> --out-dir <dir> [--check]

``--check`` regenerates in memory and fails if a checked-in artefact is
stale. Validation is strict: duplicate names, unknown keys/types,
illegal ranges, type-width vs Modbus quantity mismatch and duplicate
protocol addresses (including Modbus register overlap) are all errors.
"""

import argparse
import hashlib
import json
import os
import re
import sys

import yaml

# type -> (C type name in firmware header, byte width, int bounds or None)
TYPES = {
    "bool": ("bool", 1, (0, 1)),
    "u8": ("uint8_t", 1, (0, 255)),
    "i16": ("int16_t", 2, (-32768, 32767)),
    "u16": ("uint16_t", 2, (0, 65535)),
    "i32": ("int32_t", 4, (-2147483648, 2147483647)),
    "u32": ("uint32_t", 4, (0, 4294967295)),
    "i64": ("int64_t", 8, (-9223372036854775808, 9223372036854775807)),
    "u64": ("uint64_t", 8, (0, 18446744073709551615)),
    "f32": ("float", 4, None),
    "f64": ("double", 8, None),
}
ACCESS = ("ro", "rw", "wo")
PROTOCOLS = ("modbus", "dlt698", "dlt645", "iec104")
WORD_ORDERS = ("ABCD", "CDAB", "BADC", "DCBA")
NAME_RE = re.compile(r"^[a-z][a-z0-9_]*$")
TABLE_RE = re.compile(r"^[a-z][a-z0-9_]*$")
HEX4_RE = re.compile(r"^[0-9A-Fa-f]{8}$")
POINT_KEYS = {"name", "type", "unit", "range", "scale", "access", "protocols"}
PROTO_KEYS = {
    "modbus": {"register", "quantity", "word_order"},
    "dlt698": {"oad"},
    "dlt645": {"di"},
    "iec104": {"ioa"},
}
# Firmware proto_mask bits; keep in sync with the generated header.
PROTO_BIT = {"modbus": 0x01, "dlt698": 0x02, "dlt645": 0x04, "iec104": 0x08}
ABSENT_U32 = 0xFFFFFFFF


class PointTableError(ValueError):
    pass


def _fail(msg):
    raise PointTableError(msg)


def _is_number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def validate(doc):
    """Validate the parsed YAML document; return normalised point list."""
    if not isinstance(doc, dict):
        _fail("top level must be a mapping")
    unknown = set(doc) - {"table", "version", "points"}
    if unknown:
        _fail(f"unknown top-level keys: {sorted(unknown)}")
    table = doc.get("table")
    if not isinstance(table, str) or not TABLE_RE.match(table):
        _fail(f"table name must match {TABLE_RE.pattern}: {table!r}")
    version = doc.get("version")
    if not isinstance(version, int) or isinstance(version, bool) or version < 1:
        _fail(f"version must be a positive integer: {version!r}")
    raw_points = doc.get("points")
    if not isinstance(raw_points, list) or not raw_points:
        _fail("points must be a non-empty list")

    points = []
    seen_names = set()
    modbus_spans = []  # (start, end_exclusive, name)
    seen_addr = {"dlt698": {}, "dlt645": {}, "iec104": {}}

    for idx, raw in enumerate(raw_points):
        where = f"points[{idx}]"
        if not isinstance(raw, dict):
            _fail(f"{where}: must be a mapping")
        unknown = set(raw) - POINT_KEYS
        if unknown:
            _fail(f"{where}: unknown keys {sorted(unknown)}")
        name = raw.get("name")
        if not isinstance(name, str) or not NAME_RE.match(name):
            _fail(f"{where}: name must match {NAME_RE.pattern}: {name!r}")
        if name in seen_names:
            _fail(f"duplicate point name: {name}")
        seen_names.add(name)
        where = f"point {name}"

        ptype = raw.get("type")
        if ptype not in TYPES:
            _fail(f"{where}: illegal type {ptype!r} (allowed: {sorted(TYPES)})")
        unit = raw.get("unit")
        if not isinstance(unit, str) or not unit.strip():
            _fail(f"{where}: unit must be a non-empty string")
        access = raw.get("access", "ro")
        if access not in ACCESS:
            _fail(f"{where}: illegal access {access!r} (allowed: {list(ACCESS)})")
        scale = raw.get("scale", 1)
        if not _is_number(scale) or scale <= 0:
            _fail(f"{where}: scale must be a positive number: {scale!r}")

        rng = raw.get("range")
        if ptype == "bool":
            if rng is not None and list(rng) != [0, 1]:
                _fail(f"{where}: bool range must be [0, 1] or omitted")
            lo, hi = 0, 1
        else:
            if not (isinstance(rng, list) and len(rng) == 2
                    and all(_is_number(v) for v in rng)):
                _fail(f"{where}: range must be [lo, hi] numbers: {rng!r}")
            lo, hi = rng
            if not lo < hi:
                _fail(f"{where}: range lo must be < hi: {rng!r}")
            bounds = TYPES[ptype][2]
            if bounds is not None:
                if lo < bounds[0] or hi > bounds[1]:
                    _fail(f"{where}: range {rng!r} outside {ptype} bounds {bounds}")
                if int(lo) != lo or int(hi) != hi:
                    _fail(f"{where}: integer type range must be integral: {rng!r}")

        protocols = raw.get("protocols", {})
        if not isinstance(protocols, dict):
            _fail(f"{where}: protocols must be a mapping")
        for proto, mapping in protocols.items():
            if proto not in PROTOCOLS:
                _fail(f"{where}: unknown protocol {proto!r} (allowed: {list(PROTOCOLS)})")
            if not isinstance(mapping, dict):
                _fail(f"{where}: protocols.{proto} must be a mapping")
            unknown = set(mapping) - PROTO_KEYS[proto]
            if unknown:
                _fail(f"{where}: protocols.{proto} unknown keys {sorted(unknown)}")
            if proto == "modbus":
                reg = mapping.get("register")
                qty = mapping.get("quantity")
                order = mapping.get("word_order", "ABCD")
                if not isinstance(reg, int) or isinstance(reg, bool) or not 0 <= reg <= 65535:
                    _fail(f"{where}: modbus register must be 0..65535: {reg!r}")
                want_qty = max(1, TYPES[ptype][1] // 2)
                if qty != want_qty:
                    _fail(f"{where}: modbus quantity {qty!r} != type width "
                          f"registers {want_qty} for {ptype}")
                if reg + qty > 65536:
                    _fail(f"{where}: modbus span {reg}+{qty} exceeds 65536")
                if order not in WORD_ORDERS:
                    _fail(f"{where}: illegal word_order {order!r}")
                for start, end, other in modbus_spans:
                    if reg < end and start < reg + qty:
                        _fail(f"{where}: modbus registers [{reg},{reg + qty}) "
                              f"overlap point {other} [{start},{end})")
                modbus_spans.append((reg, reg + qty, name))
            elif proto in ("dlt698", "dlt645"):
                key = "oad" if proto == "dlt698" else "di"
                val = mapping.get(key)
                norm = str(val).replace(" ", "").replace("_", "") if val is not None else ""
                if not HEX4_RE.match(norm):
                    _fail(f"{where}: {proto} {key} must be 4 hex bytes: {val!r}")
                norm = norm.upper()
                if norm in seen_addr[proto]:
                    _fail(f"{where}: duplicate {proto} {key} {norm} "
                          f"(also point {seen_addr[proto][norm]})")
                seen_addr[proto][norm] = name
                mapping[key] = norm
            elif proto == "iec104":
                ioa = mapping.get("ioa")
                if not isinstance(ioa, int) or isinstance(ioa, bool) \
                        or not 1 <= ioa <= 16777215:
                    _fail(f"{where}: iec104 ioa must be 1..16777215: {ioa!r}")
                if ioa in seen_addr[proto]:
                    _fail(f"{where}: duplicate iec104 ioa {ioa} "
                          f"(also point {seen_addr[proto][ioa]})")
                seen_addr[proto][ioa] = name

        points.append({
            "name": name, "type": ptype, "unit": unit, "range": [lo, hi],
            "scale": scale, "access": access, "protocols": protocols,
        })
    return table, version, points


def _num(v):
    """JSON-stable number: integral floats become ints."""
    if isinstance(v, float) and v.is_integer() and abs(v) < 2**53:
        return int(v)
    return v


def gen_edgec_json(table, version, points, source_name, source_sha):
    doc = {
        "table": table,
        "version": version,
        "generated_from": source_name,
        "source_sha256": source_sha,
        "point_count": len(points),
        "points": [
            {
                "name": p["name"], "type": p["type"], "unit": p["unit"],
                "range": [_num(p["range"][0]), _num(p["range"][1])],
                "scale": _num(p["scale"]), "access": p["access"],
                "protocols": p["protocols"],
            }
            for p in points
        ],
    }
    return json.dumps(doc, indent=2, ensure_ascii=False, sort_keys=False) + "\n"


def _c_double(v):
    return repr(float(v))


def gen_firmware_header(table, version, points, source_name, source_sha):
    guard = f"POINT_TABLE_{table.upper()}_H"
    lines = [
        "/* Generated by tools/point_table/gen_point_table.py -- do not edit. */",
        f"/* Source: {source_name} (sha256 {source_sha}) table={table} version={version} */",
        "/* modular-001 style: static const table, zero malloc, no OS headers. */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#include <stdbool.h>",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "#ifdef __cplusplus",
        'extern "C" {',
        "#endif",
        "",
        "typedef enum {",
    ]
    for i, tname in enumerate(TYPES):
        lines.append(f"    POINT_TYPE_{tname.upper()} = {i},")
    lines += [
        "} point_type_t;",
        "",
        "typedef enum {",
        "    POINT_ACCESS_RO = 0,",
        "    POINT_ACCESS_RW = 1,",
        "    POINT_ACCESS_WO = 2,",
        "} point_access_t;",
        "",
        "/* proto_mask bits */",
        "#define POINT_PROTO_MODBUS 0x01u",
        "#define POINT_PROTO_DLT698 0x02u",
        "#define POINT_PROTO_DLT645 0x04u",
        "#define POINT_PROTO_IEC104 0x08u",
        "#define POINT_ADDR_ABSENT 0xFFFFFFFFu",
        "",
        "typedef struct {",
        "    const char *name;",
        "    uint8_t type;   /* point_type_t */",
        "    const char *unit;",
        "    double range_lo;",
        "    double range_hi;",
        "    double scale;",
        "    uint8_t access; /* point_access_t */",
        "    uint8_t proto_mask;",
        "    uint32_t modbus_register; /* POINT_ADDR_ABSENT if unmapped */",
        "    uint16_t modbus_quantity;",
        "    uint32_t dlt698_oad;      /* POINT_ADDR_ABSENT if unmapped */",
        "    uint32_t dlt645_di;       /* POINT_ADDR_ABSENT if unmapped */",
        "    uint32_t iec104_ioa;      /* POINT_ADDR_ABSENT if unmapped */",
        "} point_desc_t;",
        "",
        "typedef enum {",
    ]
    for i, p in enumerate(points):
        lines.append(f"    POINT_{p['name'].upper()} = {i},")
    lines += [
        f"    POINT_COUNT = {len(points)}",
        "} point_index_t;",
        "",
        f"static const point_desc_t k_point_table[{len(points)}] = {{",
    ]
    type_index = {t: i for i, t in enumerate(TYPES)}
    access_index = {a: i for i, a in enumerate(ACCESS)}
    for p in points:
        protos = p["protocols"]
        mask = 0
        for proto in protos:
            mask |= PROTO_BIT[proto]
        mb = protos.get("modbus", {})
        reg = mb.get("register", ABSENT_U32)
        qty = mb.get("quantity", 0)
        oad = int(protos["dlt698"]["oad"], 16) if "dlt698" in protos else ABSENT_U32
        di = int(protos["dlt645"]["di"], 16) if "dlt645" in protos else ABSENT_U32
        ioa = protos.get("iec104", {}).get("ioa", ABSENT_U32)
        lines.append(
            "    {\"%s\", %d, \"%s\", %s, %s, %s, %d, 0x%02Xu, "
            "0x%08Xu, %du, 0x%08Xu, 0x%08Xu, 0x%08Xu},"
            % (p["name"], type_index[p["type"]], p["unit"],
               _c_double(p["range"][0]), _c_double(p["range"][1]),
               _c_double(p["scale"]), access_index[p["access"]], mask,
               reg, qty, oad, di, ioa))
    lines += [
        "};",
        "",
        "#ifdef __cplusplus",
        "}",
        "#endif",
        "",
        f"#endif /* {guard} */",
        "",
    ]
    return "\n".join(lines)


def gen_acceptance_vectors(table, version, points, source_name, source_sha):
    vectors = []
    for p in points:
        lo, hi = p["range"]
        is_int = TYPES[p["type"]][2] is not None
        mid = (lo + hi) / 2
        if is_int:
            mid = int(mid)
            step = 1
        else:
            step = max(abs(hi - lo) * 0.01, 1e-9)
        cases = [
            {"kind": "min", "value": _num(lo), "expect": "accept"},
            {"kind": "mid", "value": _num(mid), "expect": "accept"},
            {"kind": "max", "value": _num(hi), "expect": "accept"},
            {"kind": "below_range", "value": _num(lo - step), "expect": "reject"},
            {"kind": "above_range", "value": _num(hi + step), "expect": "reject"},
        ]
        vectors.append({
            "point": p["name"], "type": p["type"], "unit": p["unit"],
            "range": [_num(lo), _num(hi)], "scale": _num(p["scale"]),
            "access": p["access"], "protocols": p["protocols"], "cases": cases,
        })
    doc = {
        "table": table, "version": version, "generated_from": source_name,
        "source_sha256": source_sha, "point_count": len(points),
        "vectors": vectors,
    }
    return json.dumps(doc, indent=2, ensure_ascii=False) + "\n"


def generate(source_path):
    """Return {filename: text} for the three artefacts."""
    with open(source_path, "rb") as fh:
        raw = fh.read()
    source_sha = hashlib.sha256(raw).hexdigest()
    source_name = os.path.basename(source_path)
    doc = yaml.safe_load(raw.decode("utf-8"))
    table, version, points = validate(doc)
    return {
        "edgec_points.json": gen_edgec_json(table, version, points, source_name, source_sha),
        "point_table_fw.h": gen_firmware_header(table, version, points, source_name, source_sha),
        "acceptance_vectors.json": gen_acceptance_vectors(
            table, version, points, source_name, source_sha),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="point-table YAML (single source of truth)")
    parser.add_argument("--out-dir", required=True, help="directory for generated artefacts")
    parser.add_argument("--check", action="store_true",
                        help="fail if checked-in artefacts differ from regenerated ones")
    args = parser.parse_args(argv)

    try:
        artefacts = generate(args.source)
    except (PointTableError, yaml.YAMLError, OSError) as exc:
        print(f"gen_point_table: error: {exc}", file=sys.stderr)
        return 1

    if args.check:
        stale = []
        for name, text in sorted(artefacts.items()):
            path = os.path.join(args.out_dir, name)
            try:
                with open(path, encoding="utf-8") as fh:
                    current = fh.read()
            except OSError:
                current = None
            if current != text:
                stale.append(path)
        if stale:
            print("gen_point_table: stale artefacts: " + ", ".join(stale), file=sys.stderr)
            return 1
        print(f"gen_point_table: {len(artefacts)} artefacts up to date")
        return 0

    os.makedirs(args.out_dir, exist_ok=True)
    for name, text in sorted(artefacts.items()):
        with open(os.path.join(args.out_dir, name), "w", encoding="utf-8") as fh:
            fh.write(text)
    print(f"gen_point_table: wrote {len(artefacts)} artefacts to {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
