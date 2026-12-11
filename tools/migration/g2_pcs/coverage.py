#!/usr/bin/env python3
"""G2 PCS read capability coverage, generated from the point table.

The PCS read capability is the read-only point-table rows that own a device
slot (DIDO_REG0..9 are slotless north-wire registers and are out of scope).
Counts and rows come from targets/iems/mappings/iems_modbus_mapping.yaml;
each row is cross-checked against g_iems_point_names and the generated
mapping header. Nothing is hand-filled except the capability state.

State counts follow the capability rule: old = v3 authoritative, shadow =
EdgeC reads beside v3, new = EdgeC authoritative. coverage = bound/total only
in state new; old and shadow report 0 covered.

Usage:
  python3 tools/migration/g2_pcs/coverage.py --state shadow --out coverage.json
  python3 tools/migration/g2_pcs/coverage.py --self-check
"""
from __future__ import annotations

import argparse
import copy
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
YAML_REL = Path("targets/iems/mappings/iems_modbus_mapping.yaml")
MODEL_REL = Path("targets/iems/app/points/iems_point_model.c")
GEN_REL = Path("targets/iems/generated/iems_modbus_mapping_gen.h")
STATES = ("old", "shadow", "new")
DENSE_NONE = 65535


def fail(message: str) -> None:
    print(f"[G2-PCS-COVERAGE] {message}")
    raise SystemExit(1)


def load_points(root: Path) -> list[dict]:
    path = root / YAML_REL
    if not path.is_file():
        fail(f"missing {path}")
    try:
        import yaml
    except ImportError:
        fail("PyYAML is required")
    doc = yaml.safe_load(path.read_text(encoding="utf-8"))
    if not isinstance(doc, dict) or doc.get("kind") != "edge_point_mapping":
        fail(f"{path}: not an edge_point_mapping schema")
    points = doc.get("points") or []
    if not points:
        fail(f"{path}: no points")
    return points


def parse_point_model(text: str) -> dict[str, tuple[int, int]]:
    entries: dict[str, tuple[int, int]] = {}
    for match in re.finditer(r'\.name\s*=\s*"([^"]+)"', text):
        tail = text[match.end():match.end() + 160]
        tag = re.search(r"\.tag_id\s*=\s*(\d+)", tail)
        dense = re.search(r"\.dense_idx\s*=\s*(\d+)", tail)
        if tag and dense:
            entries[match.group(1)] = (int(tag.group(1)), int(dense.group(1)))
    return entries


def parse_generated(text: str) -> dict[int, str]:
    return {int(handle): name for handle, name in re.findall(r"handle=(\d+) name=([A-Za-z0-9_]+)", text)}


def select_pcs_read(points: list[dict]) -> list[dict]:
    selected = []
    for point in points:
        if point.get("access") != "RO":
            continue
        if int(point.get("dense_idx", DENSE_NONE)) == DENSE_NONE:
            continue
        selected.append(point)
    return selected


def build_report(points: list[dict], model: dict, generated: dict, state: str) -> dict:
    if state not in STATES:
        raise ValueError(f"invalid state {state!r}; expected one of {STATES}")
    total = len(points)
    if total == 0:
        raise ValueError("the point table selected no PCS read points")
    rows = []
    unbound = []
    bound = 0
    for point in points:
        handle = int(point.get("handle", 0))
        name = str(point.get("name", ""))
        entry = model.get(name)
        ok = (
            entry is not None
            and entry[0] == handle
            and generated.get(handle) == name
        )
        rows.append({"tag": handle, "name": name, "state": state, "bound": ok})
        if ok:
            bound += 1
        else:
            unbound.append(name)
    counts = {key: total if state == key else 0 for key in STATES}
    covered = bound if state == "new" else 0
    return {
        "capability": "pcs-read",
        "source": str(YAML_REL),
        "generated_by": "tools/migration/g2_pcs/coverage.py",
        "selector": "access == RO && dense_idx != 65535",
        "state": state,
        "total": total,
        "bound": bound,
        "unbound": unbound,
        "old": counts["old"],
        "shadow": counts["shadow"],
        "new": counts["new"],
        "covered": covered,
        "coverage": (covered / total) if total else 0.0,
        "points": rows,
    }


def self_check(root: Path) -> int:
    points = select_pcs_read(load_points(root))
    model = parse_point_model((root / MODEL_REL).read_text(encoding="utf-8"))
    generated = parse_generated((root / GEN_REL).read_text(encoding="utf-8"))

    shadow = build_report(points, model, generated, "shadow")
    require(shadow["total"] >= 10, "expected at least the 10 committed PCS read points")
    require(shadow["bound"] == shadow["total"], "every committed point must bind")
    require(shadow["shadow"] == shadow["total"] and shadow["new"] == 0, "shadow counts")
    require(shadow["coverage"] == 0.0, "shadow coverage must be 0")

    new = build_report(points, model, generated, "new")
    require(new["new"] == new["total"] and new["coverage"] == 1.0, "new coverage")
    old = build_report(points, model, generated, "old")
    require(old["old"] == old["total"] and old["coverage"] == 0.0, "old coverage")

    mutated = copy.deepcopy(points)
    mutated[0]["name"] = "__MUTATED_POINT__"
    report = build_report(mutated, model, generated, "shadow")
    require(report["bound"] == report["total"] - 1 and report["unbound"], "mutation not detected")

    try:
        build_report(points, model, generated, "NEW")
        raise AssertionError("invalid state accepted")
    except ValueError:
        pass
    print(f"[G2-PCS-COVERAGE] self-check PASS: {shadow['total']} points, "
          f"{shadow['bound']} bound, mutation and invalid state rejected")
    return 0


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--state", default="shadow", choices=STATES)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--self-check", action="store_true")
    args = parser.parse_args()

    if args.self_check:
        return self_check(args.root)

    points = select_pcs_read(load_points(args.root))
    model = parse_point_model((args.root / MODEL_REL).read_text(encoding="utf-8"))
    generated = parse_generated((args.root / GEN_REL).read_text(encoding="utf-8"))
    try:
        report = build_report(points, model, generated, args.state)
    except ValueError as exc:
        fail(str(exc))
    text = json.dumps(report, indent=2, ensure_ascii=False) + "\n"
    if args.out:
        args.out.write_text(text, encoding="utf-8")
        print(f"[G2-PCS-COVERAGE] {args.out}: {report['bound']}/{report['total']} bound, "
              f"state {args.state}, coverage {report['coverage']:.3f}")
    else:
        print(text, end="")
    if report["unbound"]:
        print(f"[G2-PCS-COVERAGE] unbound points: {', '.join(report['unbound'])}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
