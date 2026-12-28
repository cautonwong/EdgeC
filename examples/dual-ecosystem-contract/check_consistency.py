#!/usr/bin/env python3
"""Cross-artefact consistency check for the dual-ecosystem contract.

Parses the single source (points.yaml) and all three generated
artefacts independently and asserts they agree on point count, order,
name, type, unit, range, scale, access and protocol addresses. This is
the alignment script for Stage 3B: if any artefact drifts (hand edit,
stale regeneration, generator bug) this fails.
"""

import json
import os
import re
import sys

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "point_table"))
import gen_point_table as g  # noqa: E402

ROW_RE = re.compile(
    r'\{"(?P<name>[a-z0-9_]+)", (?P<type>\d+), "(?P<unit>[^"]*)", '
    r"(?P<lo>[^,]+), (?P<hi>[^,]+), (?P<scale>[^,]+), (?P<access>\d+), "
    r"0x(?P<mask>[0-9A-F]+)u, 0x(?P<reg>[0-9A-F]+)u, (?P<qty>\d+)u, "
    r"0x(?P<oad>[0-9A-F]+)u, 0x(?P<di>[0-9A-F]+)u, 0x(?P<ioa>[0-9A-F]+)u\}")


def main():
    with open(os.path.join(HERE, "points.yaml"), encoding="utf-8") as fh:
        _table, _version, points = g.validate(yaml.safe_load(fh))
    with open(os.path.join(HERE, "generated", "edgec_points.json"),
              encoding="utf-8") as fh:
        edgec = json.load(fh)
    with open(os.path.join(HERE, "generated", "acceptance_vectors.json"),
              encoding="utf-8") as fh:
        vectors = json.load(fh)
    with open(os.path.join(HERE, "generated", "point_table_fw.h"),
              encoding="utf-8") as fh:
        header = fh.read()
    rows = [m.groupdict() for m in ROW_RE.finditer(header)]

    errors = []

    def expect(cond, msg):
        if not cond:
            errors.append(msg)

    n = len(points)
    expect(edgec["point_count"] == n, f"edgec point_count {edgec['point_count']} != {n}")
    expect(vectors["point_count"] == n,
           f"vectors point_count {vectors['point_count']} != {n}")
    expect(len(rows) == n, f"firmware rows {len(rows)} != {n}")
    expect(f"POINT_COUNT = {n}" in header, "firmware POINT_COUNT mismatch")
    expect(edgec["source_sha256"] == vectors["source_sha256"],
           "source sha256 differs between JSON artefacts")
    expect(edgec["source_sha256"] in header, "source sha256 missing from firmware header")

    type_names = list(g.TYPES)
    for i, p in enumerate(points):
        e, v, r = edgec["points"][i], vectors["vectors"][i], rows[i]
        tag = f"point[{i}] {p['name']}"
        expect(e["name"] == v["point"] == r["name"] == p["name"], f"{tag}: name drift")
        expect(e["type"] == v["type"] == type_names[int(r["type"])] == p["type"],
               f"{tag}: type drift")
        expect(e["unit"] == v["unit"] == r["unit"] == p["unit"], f"{tag}: unit drift")
        expect(e["range"] == v["range"] == p["range"], f"{tag}: range drift (json)")
        expect(float(r["lo"]) == float(p["range"][0])
               and float(r["hi"]) == float(p["range"][1]),
               f"{tag}: range drift (firmware)")
        expect(float(e["scale"]) == float(v["scale"]) == float(r["scale"])
               == float(p["scale"]), f"{tag}: scale drift")
        expect(e["access"] == v["access"] == p["access"]
               and g.ACCESS[int(r["access"])] == p["access"], f"{tag}: access drift")
        expect(e["protocols"] == v["protocols"] == p["protocols"],
               f"{tag}: protocol mapping drift (json)")
        mask = 0
        for proto in p["protocols"]:
            mask |= g.PROTO_BIT[proto]
        expect(int(r["mask"], 16) == mask, f"{tag}: proto_mask drift")
        mb = p["protocols"].get("modbus", {})
        expect(int(r["reg"], 16) == mb.get("register", g.ABSENT_U32),
               f"{tag}: modbus register drift")
        expect(int(r["qty"]) == mb.get("quantity", 0), f"{tag}: modbus quantity drift")
        oad = int(p["protocols"]["dlt698"]["oad"], 16) \
            if "dlt698" in p["protocols"] else g.ABSENT_U32
        di = int(p["protocols"]["dlt645"]["di"], 16) \
            if "dlt645" in p["protocols"] else g.ABSENT_U32
        ioa = p["protocols"].get("iec104", {}).get("ioa", g.ABSENT_U32)
        expect(int(r["oad"], 16) == oad, f"{tag}: dlt698 oad drift")
        expect(int(r["di"], 16) == di, f"{tag}: dlt645 di drift")
        expect(int(r["ioa"], 16) == ioa, f"{tag}: iec104 ioa drift")
        cases = {c["kind"]: c for c in v["cases"]}
        expect(cases["min"]["value"] == p["range"][0]
               and cases["min"]["expect"] == "accept", f"{tag}: min vector wrong")
        expect(cases["max"]["value"] == p["range"][1]
               and cases["max"]["expect"] == "accept", f"{tag}: max vector wrong")
        expect(cases["below_range"]["value"] < p["range"][0]
               and cases["below_range"]["expect"] == "reject",
               f"{tag}: below_range vector wrong")
        expect(cases["above_range"]["value"] > p["range"][1]
               and cases["above_range"]["expect"] == "reject",
               f"{tag}: above_range vector wrong")

    if errors:
        for err in errors:
            print(f"INCONSISTENT: {err}", file=sys.stderr)
        return 1
    print(f"check_consistency: {n} points aligned across source + 3 artefacts")
    return 0


if __name__ == "__main__":
    sys.exit(main())
