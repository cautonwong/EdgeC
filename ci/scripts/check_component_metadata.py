#!/usr/bin/env python3
"""Validate component.meta against the machine-readable architecture record."""

import argparse
import os
import re
import sys

from c_source_scan import (
    NON_TARGET_LAYERS,
    SHARED_PRUNE_DIRS,
    require_nonempty,
    skip_subtree,
)

# component.meta is required of the component and adapter layers.
COMPONENT_LAYERS = tuple(
    layer for layer in NON_TARGET_LAYERS if layer in ("components", "infra")
)

REQUIRED = [
    "name", "version", "maturity", "owner", "subdomain", "language", "abi_stability",
    "foundation", "ports_required", "allowed_owners", "ram_bytes_max",
    "stack_bytes_max", "heap", "lts",
]
MATURITY = {"incubating", "stable", "maintenance", "deprecated"}
SUBDOMAIN = {"core", "supporting"}
ABI = {"source-only", "abi-stable"}
HEAP = {"none", "bounded"}
SEMVER = re.compile(r"^\d+\.\d+\.\d+$")
BASELINE = os.path.join("ci", "baseline", "component_boundary.txt")


def load_meta(path):
    data = {}
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            key, _, value = line.partition("=")
            data[key.strip()] = value.strip()
    return data


def split_list(value):
    return [item.strip() for item in value.split(",") if item.strip()]


def baseline_owners(root, component):
    path = os.path.join(root, BASELINE)
    if not os.path.exists(path):
        return set()
    owners = set()
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if line and not line.startswith("#"):
                name, owner = line.split("|", 1)
                if name == component:
                    owners.add(owner)
    return owners


def validate(path, root):
    component = os.path.basename(os.path.dirname(path))
    data = load_meta(path)
    problems = []
    for key in REQUIRED:
        if key not in data:
            problems.append(f"missing field: {key}")
    if data.get("name") != component:
        problems.append(f"name must be {component}")
    if not SEMVER.match(data.get("version", "")):
        problems.append("version must be MAJOR.MINOR.PATCH")
    if data.get("maturity") not in MATURITY:
        problems.append("maturity is invalid")
    if not data.get("owner"):
        problems.append("owner is required")
    if data.get("subdomain") not in SUBDOMAIN:
        problems.append("subdomain must be core or supporting")
    if not data.get("language"):
        problems.append("language is required")
    if data.get("abi_stability") not in ABI:
        problems.append("abi_stability is invalid")
    if not data.get("foundation"):
        problems.append("foundation is required")
    for key in ("ram_bytes_max", "stack_bytes_max"):
        try:
            int(data.get(key, ""))
        except ValueError:
            problems.append(f"{key} must be an integer")
    if data.get("heap") not in HEAP:
        problems.append("heap must be none or bounded")
    if data.get("lts") not in {"true", "false"}:
        problems.append("lts must be true or false")
    if data.get("maturity") == "stable":
        try:
            budgeted = int(data.get("ram_bytes_max", "0")) > 0
        except ValueError:
            budgeted = False
        if not budgeted:
            problems.append("stable components need a real RAM budget")
        if data.get("backup_owner", "unassigned") == "unassigned":
            problems.append("stable components need a backup_owner")

    declared = set(split_list(data.get("allowed_owners", "")))
    recorded = baseline_owners(root, component)
    if recorded and declared != recorded:
        problems.append(
            f"allowed_owners {sorted(declared)} do not match baseline {sorted(recorded)}"
        )
    return problems


def component_dirs(root):
    """Directories that declare a component: a component.meta or an add_library."""
    units = set()
    for layer in COMPONENT_LAYERS:
        base = os.path.join(root, layer)
        if not os.path.isdir(base):
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = sorted(
                d for d in dirnames
                if not d.startswith(".") and d not in SHARED_PRUNE_DIRS
            )
            if skip_subtree(dirpath, root):
                dirnames[:] = []
                continue
            if "component.meta" in filenames:
                units.add(dirpath)
                continue
            cmake = os.path.join(dirpath, "CMakeLists.txt")
            if not os.path.exists(cmake):
                continue
            with open(cmake, encoding="utf-8", errors="replace") as handle:
                if re.search(r"\badd_library\s*\(", handle.read()):
                    units.add(dirpath)
    return units


def main():
    parser = argparse.ArgumentParser(description="Validate component.meta files.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)

    is_fixture = os.path.basename(root).startswith(("good_", "bad_"))
    units = require_nonempty("COMPONENT_METADATA_GUARD", sorted(component_dirs(root)))
    require_nonempty(
        "COMPONENT_METADATA_GUARD",
        [unit for unit in units if os.path.exists(os.path.join(unit, "component.meta"))],
    )
    problems = []
    for unit in units:
        rel = os.path.relpath(unit, root).replace(os.sep, "/")
        path = os.path.join(unit, "component.meta")
        if not os.path.exists(path):
            if not is_fixture:
                problems.append(f"{rel}|missing component.meta")
            continue
        for problem in validate(path, root):
            problems.append(f"{rel}/component.meta|{problem}")

    if problems:
        print("❌ [COMPONENT_METADATA_GUARD] violations:")
        for problem in problems:
            print(f"   - {problem}")
        return 1

    print("✅ [COMPONENT_METADATA_GUARD] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
