#!/usr/bin/env python3
"""W2-07: IEMS Modbus point mapping single-source guard.

`targets/iems/mappings/iems_modbus_mapping.yaml` is the only source of the
declared Modbus points (legacy measurements + v3 DIDO_REG0..9). `hx schema
verify --strict-stale` must reproduce
`targets/iems/generated/iems_modbus_mapping_gen.h` byte-for-byte, and the
generated table must agree with the product-side tables so name/tag/dense can
never drift by hand:

  - iems_point_model.c        (g_iems_point_names: name/tag_id/dense_idx)
  - iems_driver_adapter.c     (s_iems_tag_metadata: id/name; no hand table)
  - iems_product_profile.c    (native register -> tag translation)

Exit 0 only when hx validation, the byte-verify, and every cross-table check
agree; any tampered YAML/header/table fails closed.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys

TAG = "[IEMS_POINT_MAPPING]"
REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

YAML_REL = os.path.join("targets", "iems", "mappings", "iems_modbus_mapping.yaml")
GEN_REL = os.path.join("targets", "iems", "generated")
MODEL_REL = os.path.join("targets", "iems", "app", "points", "iems_point_model.c")
DRIVER_REL = os.path.join("targets", "iems", "app", "iems_driver_adapter.c")
PROFILE_REL = os.path.join("targets", "iems", "mappings", "iems_product_profile.c")


def find_hx(root):
    candidates = [
        os.path.join(root, ".local", "linux-x86_64", "bin", "hx"),
        os.path.join(REPO_ROOT, ".local", "linux-x86_64", "bin", "hx"),
    ]
    found = shutil.which("hx")
    if found:
        candidates.append(found)
    for path in candidates:
        if path and os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return None


def run(cmd):
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def _scalar(value):
    value = value.strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
        return value[1:-1]
    try:
        return int(value)
    except ValueError:
        pass
    try:
        return float(value)
    except ValueError:
        pass
    return value


def _parse_points_minimal(text):
    """Fallback reader for this schema's simple YAML (no PyYAML on all Pythons).

    Handles the flat shape the file uses: `points:` then `- key: value` maps
    with scalar values; inline `address: { ... }` is kept as a string and not
    needed by the cross-checks. A tampered name/value still parses, so the
    refutations exercise the real checks.
    """
    points = []
    current = None
    in_points = False
    for raw in text.splitlines():
        line = raw.rstrip()
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if stripped == "points:":
            in_points = True
            continue
        if not in_points:
            continue
        if stripped.startswith("- "):
            if current is not None:
                points.append(current)
            current = {}
            key, sep, value = stripped[2:].partition(":")
            if sep:
                current[key.strip()] = _scalar(value)
            continue
        if current is None:
            continue
        key, sep, value = stripped.partition(":")
        if sep:
            current[key.strip()] = _scalar(value)
    if current is not None:
        points.append(current)
    return points


def load_yaml_points(path):
    text = read(path)
    try:
        import yaml
    except ImportError:
        points = _parse_points_minimal(text)
        if not points:
            raise SystemExit(f"{TAG} {path}: cannot parse points (no PyYAML)")
        return points
    doc = yaml.safe_load(text)
    if not isinstance(doc, dict) or doc.get("kind") != "edge_point_mapping":
        raise SystemExit(f"{TAG} {path}: not an edge_point_mapping schema")
    return doc.get("points", [])


def parse_tag_metadata(text):
    return {
        int(tag): name
        for tag, name in re.findall(r"\.id\s*=\s*(\d+)\s*,\s*\.name\s*=\s*\"([^\"]+)\"", text)
    }


def parse_point_model(text):
    entries = {}
    for match in re.finditer(r"\.name\s*=\s*\"([^\"]+)\"", text):
        tail = text[match.end():match.end() + 160]
        tag = re.search(r"\.tag_id\s*=\s*(\d+|IEMS_POINT_TAG_NONE)", tail)
        dense = re.search(r"\.dense_idx\s*=\s*(\d+|IEMS_POINT_DENSE_NONE)", tail)
        if tag and dense:
            # The slotless sentinel is written as dense_idx: 65535 in the YAML.
            dense_text = "65535" if dense.group(1) == "IEMS_POINT_DENSE_NONE" else dense.group(1)
            entries[match.group(1)] = (tag.group(1), dense_text)
    return entries


def parse_profile_native_tags(text):
    """native register -> tag translations from iems_product_native_tag()."""
    return {
        int(native): int(tag)
        for native, tag in re.findall(r"case\s+(\d+)u:.*?\*tag_id\s*=\s*(\d+)u;", text, re.S)
    }


def parse_profile_points(text):
    points = []
    for match in re.finditer(r"\.name\s*=\s*\"([^\"]+)\"", text):
        block = text[match.start():match.start() + 700]
        native = re.search(r"\.native_id\s*=\s*(\d+)u", block)
        scale = re.search(r"\.scale\s*=\s*([0-9.]+)", block)
        vtype = re.search(r"\.type\s*=\s*\(uint8_t\)(EDGE_VAL_[A-Z0-9_]+)", block)
        if native and scale and vtype:
            points.append((match.group(1), int(native.group(1)), float(scale.group(1)),
                           vtype.group(1)))
    return points


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    root = os.path.abspath(args.root)

    yaml_path = os.path.join(root, YAML_REL)
    gen_dir = os.path.join(root, GEN_REL)
    for path in (yaml_path, gen_dir):
        if not os.path.exists(path):
            print(f"{TAG} missing {path}")
            return 1
    hx = find_hx(root)
    if not hx:
        print(f"{TAG} hx binary not found (.local/linux-x86_64/bin/hx)")
        return 1

    problems = []
    rc, out = run([hx, "schema", "self-check"])
    if rc != 0:
        print(f"{TAG} hx schema self-check failed:\n{out}")
        return 1
    rc, out = run([hx, "schema", "validate", yaml_path])
    if rc != 0:
        print(f"{TAG} DRIFT: hx schema validate rejected the YAML:\n{out}")
        return 1
    rc, out = run([hx, "schema", "verify", yaml_path, "-o", gen_dir, "--strict-stale"])
    if rc != 0:
        print(f"{TAG} DRIFT: generated header does not match the YAML:\n{out}")
        return 1

    points = load_yaml_points(yaml_path)
    if not points:
        print(f"{TAG} DRIFT: YAML declares no points")
        return 1

    model = parse_point_model(read(os.path.join(root, MODEL_REL))) if os.path.isfile(
        os.path.join(root, MODEL_REL)) else {}
    metadata = parse_tag_metadata(read(os.path.join(root, DRIVER_REL))) if os.path.isfile(
        os.path.join(root, DRIVER_REL)) else {}
    driver_text = read(os.path.join(root, DRIVER_REL)) if os.path.isfile(
        os.path.join(root, DRIVER_REL)) else ""

    if "iems_modbus_mapping_gen.h" not in driver_text:
        problems.append("driver does not include the generated point-mapping header")
    if re.search(r"static\s+const\s+modbus_map_t\s+s_modbus_points\s*\[\s*\]", driver_text):
        problems.append("driver still carries a hand-written s_modbus_points[] table")

    yaml_tags = set()
    for point in points:
        handle = int(point.get("handle", 0))
        name = str(point.get("name", ""))
        yaml_tags.add(handle)
        if metadata.get(handle) != name:
            problems.append(
                f"XCHECK: YAML handle {handle} name {name!r} != s_iems_tag_metadata "
                f"{metadata.get(handle)!r}")
        entry = model.get(name)
        if entry is None:
            problems.append(f"XCHECK: YAML point {name!r} missing from g_iems_point_names")
            continue
        tag_field, dense_field = entry
        expected_tag = str(handle)
        if tag_field != expected_tag:
            problems.append(
                f"XCHECK: g_iems_point_names {name!r} tag {tag_field} != YAML handle {handle}")
        dense = point.get("dense_idx")
        if dense is None:
            problems.append(f"XCHECK: YAML point {name!r} lacks dense_idx metadata")
        elif dense_field != str(dense):
            problems.append(
                f"XCHECK: g_iems_point_names {name!r} dense {dense_field} != YAML dense {dense}")

    profile_text = read(os.path.join(root, PROFILE_REL)) if os.path.isfile(
        os.path.join(root, PROFILE_REL)) else ""
    translations = parse_profile_native_tags(profile_text)
    for native, tag in sorted(translations.items()):
        if tag not in yaml_tags:
            problems.append(
                f"XCHECK: product-profile native {native} maps to tag {tag} "
                "which is not in the YAML table")
    yaml_by_tag = {int(p.get("handle", 0)): p for p in points}
    for name, native, scale, vtype in parse_profile_points(profile_text):
        tag = translations.get(native)
        if tag is None:
            problems.append(
                f"XCHECK: profile point {name!r} native {native} has no tag translation")
            continue
        if tag not in yaml_by_tag:
            problems.append(
                f"XCHECK: profile point {name!r} translates to tag {tag} "
                "which is not in the YAML table")

    if problems:
        for problem in problems:
            print(f"{TAG} {problem}")
        print(f"{TAG} FAIL: point-mapping cross-table consistency is broken")
        return 1
    print(f"{TAG} verified {len(points)} Modbus points: YAML == generated == point model == "
          "tag metadata == product profile")
    return 0


if __name__ == "__main__":
    sys.exit(main())
