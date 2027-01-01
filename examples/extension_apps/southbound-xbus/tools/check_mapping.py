#!/usr/bin/env python3
"""Three-way consistency check for the southbound-xbus semantic mapping.

Single sources checked:
  1. include/xbus.h  XBUS_POINTS(X) macro table (code)
  2. config/edge_point_mapping.yaml (hx edge_point_mapping style)
  3. manifest.json contributes.telemetry.points + capabilities.points.publish

Checks point names, units, semantic_id uniqueness, scale, TLV type and the
published point names match across all three.  Any mismatch exits non-zero.
--selftest copies the package inputs to a temp dir and verifies tampered
copies (unit mismatch, duplicate semantic_id, missing manifest point,
missing publish entry) are rejected while the clean copy passes.
"""
import argparse
import json
import os
import shutil
import sys
import tempfile
from fractions import Fraction


def _parse_code_points(path):
    with open(path, encoding="utf-8") as f:
        text = f.read()
    start = text.find("#define XBUS_POINTS(X)")
    end = text.find("typedef struct", start)
    if start < 0 or end < 0:
        raise ValueError("XBUS_POINTS table not found in xbus.h")
    block = text[start:end].replace("\\\n", " ")
    import re
    rows = re.findall(
        r'X\(\s*0x([0-9A-Fa-f]{2})\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*'
        r'"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*(\d+)\s*,\s*(\d+)\s*\)',
        block)
    points = []
    for tlv, name, pub, sem, unit, num, den in rows:
        points.append({
            "tlv_type": int(tlv, 16),
            "name": name,
            "publish": pub,
            "semantic_id": sem,
            "unit": unit,
            "scale": Fraction(int(num), int(den)),
        })
    return points


def _load_yaml(path):
    try:
        import yaml
    except ImportError:
        return None, "PyYAML not installed (prerequisite missing)"
    try:
        with open(path, encoding="utf-8") as f:
            return yaml.safe_load(f), None
    except Exception as exc:
        return None, f"yaml parse failed: {exc}"


def validate_package(pkg):
    errors = []
    header = os.path.join(pkg, "include", "xbus.h")
    mapping_path = os.path.join(pkg, "config", "edge_point_mapping.yaml")
    manifest_path = os.path.join(pkg, "manifest.json")

    try:
        code = _parse_code_points(header)
    except OSError as exc:
        return [f"code table unreadable: {exc}"], None
    except ValueError as exc:
        return [str(exc)], None
    if not code:
        errors.append("code XBUS_POINTS table is empty")

    data, yerr = _load_yaml(mapping_path)
    if yerr:
        return errors + [yerr], None
    try:
        with open(manifest_path, encoding="utf-8") as f:
            manifest = json.load(f)
    except (OSError, json.JSONDecodeError) as exc:
        return errors + [f"manifest unreadable: {exc}"], None

    if not isinstance(data, dict):
        return errors + ["edge_point_mapping is not a mapping"], None
    if data.get("kind") != "edge_point_mapping":
        errors.append("kind must be edge_point_mapping")
    if data.get("schema_version") != 1:
        errors.append("schema_version must be 1")
    ypoints = data.get("points") or []
    if not isinstance(ypoints, list) or not ypoints:
        return errors + ["mapping points must be a non-empty list"], None

    # Code-side uniqueness.
    for field in ("name", "semantic_id", "publish", "tlv_type"):
        vals = [p[field] for p in code]
        if len(vals) != len(set(vals)):
            errors.append(f"code table has duplicate {field}")
    for p in code:
        expected_pub = f"app.southbound-xbus.{p['name']}"
        if p["publish"] != expected_pub:
            errors.append(
                f"code publish name {p['publish']!r} != {expected_pub!r}")

    # YAML side uniqueness and shape.
    ynames = [p.get("name") for p in ypoints]
    ysem = [p.get("semantic_id") for p in ypoints]
    if len(ynames) != len(set(ynames)):
        errors.append("mapping has duplicate point name")
    if len(ysem) != len(set(ysem)):
        errors.append("mapping has duplicate semantic_id")
    code_by_name = {p["name"]: p for p in code}
    yaml_by_name = {}
    for p in ypoints:
        name = p.get("name")
        if name in yaml_by_name:
            errors.append(f"duplicate mapping point name {name!r}")
        yaml_by_name[name] = p
        if name not in code_by_name:
            errors.append(f"mapping point {name!r} missing from code table")
            continue
        cp = code_by_name[name]
        if p.get("unit") != cp["unit"]:
            errors.append(
                f"{name}: yaml unit {p.get('unit')!r} != code unit {cp['unit']!r}")
        if p.get("semantic_id") != cp["semantic_id"]:
            errors.append(
                f"{name}: yaml semantic_id {p.get('semantic_id')!r} != code "
                f"{cp['semantic_id']!r}")
        try:
            scale = Fraction(str(p.get("scale")))
        except (ValueError, TypeError):
            errors.append(f"{name}: invalid scale {p.get('scale')!r}")
        else:
            if scale != cp["scale"]:
                errors.append(
                    f"{name}: yaml scale {p.get('scale')} != code scale "
                    f"{cp['scale']}")
        tlv = p.get("tlv_type")
        if isinstance(tlv, str):
            try:
                tlv = int(tlv, 0)
            except ValueError:
                tlv = None
        if tlv != cp["tlv_type"]:
            errors.append(
                f"{name}: yaml tlv_type {p.get('tlv_type')!r} != code "
                f"0x{cp['tlv_type']:02x}")
    if set(ynames) != set(code_by_name):
        missing = sorted(set(code_by_name) - set(ynames))
        if missing:
            errors.append(f"code points missing from mapping: {missing}")

    # Manifest side: contributes telemetry points and publish capability.
    contributes = (((manifest.get("contributes") or {}).get("telemetry") or {})
                   .get("points") or [])
    if not isinstance(contributes, list) or not contributes:
        errors.append("manifest contributes.telemetry.points must be non-empty")
        contributes = []
    cnames = [p.get("name") for p in contributes]
    if len(cnames) != len(set(cnames)):
        errors.append("manifest contributes has duplicate point name")
    cby = {p.get("name"): p for p in contributes}
    if set(cnames) != set(code_by_name):
        errors.append(
            f"manifest contributes points {sorted(cnames)} != code "
            f"{sorted(code_by_name)}")
    for name, cp in code_by_name.items():
        if name not in cby:
            continue
        if cby[name].get("unit") != cp["unit"]:
            errors.append(
                f"{name}: manifest unit {cby[name].get('unit')!r} != code "
                f"{cp['unit']!r}")

    publish_cap = (((manifest.get("capabilities") or {}).get("points") or {})
                   .get("publish") or [])
    if not isinstance(publish_cap, list):
        errors.append("manifest capabilities.points.publish must be a list")
        publish_cap = []
    if len(publish_cap) != len(set(publish_cap)):
        errors.append("manifest capabilities.points.publish has duplicates")
    expected_pubs = {p["publish"] for p in code}
    if set(publish_cap) != expected_pubs:
        errors.append(
            f"manifest publish capability {sorted(publish_cap)} != code "
            f"{sorted(expected_pubs)}")
    return errors, {
        "code": code,
        "yaml": ypoints,
        "manifest_points": contributes,
        "manifest_publish": publish_cap,
    }


def _copy_inputs(src_pkg, dst_pkg):
    os.makedirs(os.path.join(dst_pkg, "include"), exist_ok=True)
    os.makedirs(os.path.join(dst_pkg, "config"), exist_ok=True)
    shutil.copy2(os.path.join(src_pkg, "include", "xbus.h"),
                 os.path.join(dst_pkg, "include", "xbus.h"))
    shutil.copy2(os.path.join(src_pkg, "config", "edge_point_mapping.yaml"),
                 os.path.join(dst_pkg, "config", "edge_point_mapping.yaml"))
    shutil.copy2(os.path.join(src_pkg, "manifest.json"),
                 os.path.join(dst_pkg, "manifest.json"))


def selftest(pkg):
    checks = []
    with tempfile.TemporaryDirectory() as tmp:
        clean = os.path.join(tmp, "clean")
        _copy_inputs(pkg, clean)
        errs, _ = validate_package(clean)
        if errs:
            print("selftest FAIL clean copy rejected: " + "; ".join(errs))
            return False
        checks.append("clean copy accepted")

        def tamper(label, relpath, old, new):
            dst = os.path.join(tmp, label)
            _copy_inputs(pkg, dst)
            path = os.path.join(dst, relpath)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            if old not in text:
                print(f"selftest FAIL {label}: fixture anchor not found")
                return False
            with open(path, "w", encoding="utf-8") as f:
                f.write(text.replace(old, new, 1))
            errs, _ = validate_package(dst)
            if not errs:
                print(f"selftest FAIL {label}: tamper not detected")
                return False
            print(f"  ok selftest {label}: {errs[0]}")
            checks.append(label)
            return True

        if not tamper("yaml_unit_mismatch",
                      "config/edge_point_mapping.yaml",
                      "unit: degC", "unit: K"):
            return False
        if not tamper("yaml_duplicate_semantic",
                      "config/edge_point_mapping.yaml",
                      "semantic_id: xbus.env.humidity",
                      "semantic_id: xbus.env.temperature"):
            return False
        if not tamper("manifest_missing_point",
                      "manifest.json",
                      '"name": "gas_ppm",', '"name": "gas_removed",'):
            return False
        if not tamper("manifest_missing_publish",
                      "manifest.json",
                      '"app.southbound-xbus.supply_voltage"',
                      '"app.southbound-xbus.other"'):
            return False
    print(f"check_mapping selftest ok: {len(checks)} controls passed")
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", default=os.path.dirname(
        os.path.dirname(os.path.abspath(__file__))))
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    pkg = os.path.abspath(args.package)
    if args.selftest:
        return 0 if selftest(pkg) else 1
    errors, info = validate_package(pkg)
    if errors:
        for err in errors:
            print(f"❌ check_mapping: {err}", file=sys.stderr)
        return 1
    print(f"ok check_mapping: {len(info['code'])} points consistent across "
          "xbus.h / edge_point_mapping.yaml / manifest.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
