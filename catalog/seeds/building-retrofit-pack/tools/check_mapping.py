#!/usr/bin/env python3
"""Three-way consistency check for the building-retrofit-pack semantic mapping.

Single sources checked:
  1. building_retrofit.h  BR_POINTS(X) macro table (code)
  2. config/edge_point_mapping.yaml (hx edge_point_mapping style, scheme B)
  3. manifest.json contributes.telemetry.points + capabilities.points.publish

Checks handle/name/semantic_id/value_type/access/unit/min/max, BACnet
object type/instance/property, semantic_id uniqueness, and the published point
names match across all three.  Any mismatch exits non-zero.
--selftest copies the package inputs to a temp dir and verifies tampered
copies (unit mismatch, duplicate semantic_id, deleted point, instance
mismatch, missing manifest point, missing publish entry, manifest unit
mismatch) are rejected while the clean copy passes.
"""
import argparse
import json
import os
import re
import shutil
import sys
import tempfile

OBJ_TYPES = {"analog-input": 0, "analog-output": 1, "binary-input": 3,
             "device": 8}
PROP_NAMES = {85: "present-value", 0: "derived-online"}
MANIFEST_TYPES = {"Real": "number", "Unsigned": "integer",
                  "Enumerated": "integer", "Boolean": "boolean"}


def _parse_code_points(path):
    with open(path, encoding="utf-8") as f:
        text = f.read()
    start = text.find("#define BR_POINTS(X)")
    end = text.find("typedef struct", start)
    if start < 0 or end < 0:
        raise ValueError("BR_POINTS table not found in building_retrofit.h")
    block = text[start:end].replace("\\\n", " ")
    rows = re.findall(
        r'X\(\s*(\d+)\s*,\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*"([^"]*)"\s*,\s*'
        r'"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*'
        r'"([^"]+)"\s*\)',
        block)
    points = []
    for (handle, name, sem, unit, vtype, access, otype, inst, prop,
         pub) in rows:
        points.append({
            "handle": int(handle),
            "name": name,
            "semantic_id": sem,
            "unit": unit,
            "value_type": vtype,
            "access": access,
            "object_type": int(otype),
            "instance": int(inst),
            "property_id": int(prop),
            "publish": pub,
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


def _is_num(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def _is_int(value):
    return isinstance(value, int) and not isinstance(value, bool)


def validate_package(pkg):
    errors = []
    header = os.path.join(pkg, "building_retrofit.h")
    mapping_path = os.path.join(pkg, "config", "edge_point_mapping.yaml")
    manifest_path = os.path.join(pkg, "manifest.json")

    try:
        code = _parse_code_points(header)
    except OSError as exc:
        return [f"code table unreadable: {exc}"], None
    except ValueError as exc:
        return [str(exc)], None
    if not code:
        errors.append("code BR_POINTS table is empty")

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
    if data.get("protocol") != "bacnet":
        errors.append("protocol must be bacnet")
    ypoints = data.get("points") or []
    if not isinstance(ypoints, list) or not ypoints:
        return errors + ["mapping points must be a non-empty list"], None

    # Code-side uniqueness and vocabulary.
    for field in ("handle", "name", "semantic_id", "publish"):
        vals = [p[field] for p in code]
        if len(vals) != len(set(vals)):
            errors.append(f"code table has duplicate {field}")
    for p in code:
        expected_pub = f"app.building-retrofit-pack.{p['name']}"
        if p["publish"] != expected_pub:
            errors.append(
                f"code publish name {p['publish']!r} != {expected_pub!r}")
        if p["value_type"] not in MANIFEST_TYPES:
            errors.append(f"{p['name']}: unknown code value_type "
                          f"{p['value_type']!r}")
        if p["object_type"] not in OBJ_TYPES.values():
            errors.append(f"{p['name']}: unknown code object_type "
                          f"{p['object_type']}")
        if p["property_id"] not in PROP_NAMES:
            errors.append(f"{p['name']}: unknown code property_id "
                          f"{p['property_id']}")

    # YAML side uniqueness and shape.
    ynames = [p.get("name") if isinstance(p, dict) else None
              for p in ypoints]
    ysem = [p.get("semantic_id") if isinstance(p, dict) else None
            for p in ypoints]
    yhandles = [p.get("handle") if isinstance(p, dict) else None
                for p in ypoints]
    if len(ynames) != len(set(ynames)):
        errors.append("mapping has duplicate point name")
    if len(ysem) != len(set(ysem)):
        errors.append("mapping has duplicate semantic_id")
    if len(yhandles) != len(set(yhandles)):
        errors.append("mapping has duplicate handle")

    code_by_name = {p["name"]: p for p in code}
    yaml_by_name = {}
    for p in ypoints:
        if not isinstance(p, dict):
            errors.append("mapping point entry is not a mapping")
            continue
        name = p.get("name")
        if not isinstance(name, str):
            errors.append("mapping point has no string name")
            continue
        if name in yaml_by_name:
            errors.append(f"duplicate mapping point name {name!r}")
        yaml_by_name[name] = p
        for field in ("handle", "name", "semantic_id", "value_type", "access",
                      "unit", "min", "max", "bacnet_object_type",
                      "bacnet_instance", "bacnet_property"):
            if field not in p:
                errors.append(f"{name}: mapping missing field {field}")
        if not _is_int(p.get("handle")):
            errors.append(f"{name}: invalid handle {p.get('handle')!r}")
        if not _is_num(p.get("min")) or not _is_num(p.get("max")):
            errors.append(f"{name}: min/max must be numbers")
        elif not p["min"] < p["max"]:
            errors.append(f"{name}: min must be < max")
        if p.get("bacnet_object_type") not in OBJ_TYPES:
            errors.append(f"{name}: invalid bacnet_object_type "
                          f"{p.get('bacnet_object_type')!r}")
        if not _is_int(p.get("bacnet_instance")):
            errors.append(f"{name}: invalid bacnet_instance "
                          f"{p.get('bacnet_instance')!r}")
        if p.get("bacnet_property") not in PROP_NAMES.values():
            errors.append(f"{name}: invalid bacnet_property "
                          f"{p.get('bacnet_property')!r}")
        if name not in code_by_name:
            errors.append(f"mapping point {name!r} missing from code table")
            continue
        cp = code_by_name[name]
        if p.get("handle") != cp["handle"]:
            errors.append(
                f"{name}: yaml handle {p.get('handle')!r} != code "
                f"{cp['handle']}")
        if p.get("semantic_id") != cp["semantic_id"]:
            errors.append(
                f"{name}: yaml semantic_id {p.get('semantic_id')!r} != code "
                f"{cp['semantic_id']!r}")
        if p.get("unit") != cp["unit"]:
            errors.append(
                f"{name}: yaml unit {p.get('unit')!r} != code unit "
                f"{cp['unit']!r}")
        if p.get("value_type") != cp["value_type"]:
            errors.append(
                f"{name}: yaml value_type {p.get('value_type')!r} != code "
                f"{cp['value_type']!r}")
        if p.get("access") != cp["access"]:
            errors.append(
                f"{name}: yaml access {p.get('access')!r} != code "
                f"{cp['access']!r}")
        if p.get("bacnet_object_type") in OBJ_TYPES:
            if OBJ_TYPES[p["bacnet_object_type"]] != cp["object_type"]:
                errors.append(
                    f"{name}: yaml bacnet_object_type "
                    f"{p['bacnet_object_type']!r} != code object_type "
                    f"{cp['object_type']}")
        if p.get("bacnet_instance") != cp["instance"]:
            errors.append(
                f"{name}: yaml bacnet_instance {p.get('bacnet_instance')!r} "
                f"!= code instance {cp['instance']}")
        if p.get("bacnet_property") in PROP_NAMES.values():
            if p["bacnet_property"] != PROP_NAMES[cp["property_id"]]:
                errors.append(
                    f"{name}: yaml bacnet_property "
                    f"{p['bacnet_property']!r} != code property "
                    f"{PROP_NAMES[cp['property_id']]!r}")
    if set(ynames) != set(code_by_name):
        missing = sorted(set(code_by_name) - set(ynames))
        extra = sorted(set(ynames) - set(code_by_name))
        if missing:
            errors.append(f"code points missing from mapping: {missing}")
        if extra:
            errors.append(f"mapping has unknown extra points: {extra}")

    # Manifest side: contributes telemetry points and publish capability.
    contributes = (((manifest.get("contributes") or {}).get("telemetry") or {})
                   .get("points") or [])
    if not isinstance(contributes, list) or not contributes:
        errors.append("manifest contributes.telemetry.points must be non-empty")
        contributes = []
    cnames = [p.get("name") for p in contributes
              if isinstance(p, dict)]
    if len(cnames) != len(set(cnames)):
        errors.append("manifest contributes has duplicate point name")
    cby = {p.get("name"): p for p in contributes if isinstance(p, dict)}
    if set(cnames) != set(code_by_name):
        errors.append(
            f"manifest contributes points {sorted(str(n) for n in cnames)} "
            f"!= code {sorted(code_by_name)}")
    for name, cp in code_by_name.items():
        if name not in cby:
            continue
        if cby[name].get("unit") != cp["unit"]:
            errors.append(
                f"{name}: manifest unit {cby[name].get('unit')!r} != code "
                f"{cp['unit']!r}")
        want_type = MANIFEST_TYPES.get(cp["value_type"])
        if cby[name].get("type") != want_type:
            errors.append(
                f"{name}: manifest type {cby[name].get('type')!r} != "
                f"{want_type!r} for code value_type {cp['value_type']!r}")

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
    os.makedirs(os.path.join(dst_pkg, "config"), exist_ok=True)
    shutil.copy2(os.path.join(src_pkg, "building_retrofit.h"),
                 os.path.join(dst_pkg, "building_retrofit.h"))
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

        def tamper_delete_point(label, relpath, anchor):
            dst = os.path.join(tmp, label)
            _copy_inputs(pkg, dst)
            path = os.path.join(dst, relpath)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            idx = text.find(anchor)
            if idx < 0:
                print(f"selftest FAIL {label}: fixture anchor not found")
                return False
            with open(path, "w", encoding="utf-8") as f:
                f.write(text[:idx])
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
                      "semantic_id: building.hvac.zone_temp_setpoint_c",
                      "semantic_id: building.hvac.zone_temp_c"):
            return False
        if not tamper_delete_point("yaml_missing_point",
                                   "config/edge_point_mapping.yaml",
                                   "  - handle: 4\n"):
            return False
        if not tamper("yaml_instance_mismatch",
                      "config/edge_point_mapping.yaml",
                      "    bacnet_instance: 2\n",
                      "    bacnet_instance: 9\n"):
            return False
        if not tamper("manifest_missing_point",
                      "manifest.json",
                      '"name": "zone_temp_setpoint_c",',
                      '"name": "zone_temp_removed",'):
            return False
        if not tamper("manifest_missing_publish",
                      "manifest.json",
                      '"app.building-retrofit-pack.zone_temp_c"',
                      '"app.building-retrofit-pack.other"'):
            return False
        if not tamper("manifest_unit_mismatch",
                      "manifest.json",
                      '"unit": "degC"', '"unit": "K"'):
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
          "building_retrofit.h / edge_point_mapping.yaml / manifest.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
