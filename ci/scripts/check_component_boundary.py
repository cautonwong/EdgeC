#!/usr/bin/env python3
"""Component boundary guard.

A component may include its own headers, system headers, and the owners in the
shrink-only baseline. New owners fail. A component-specific forbidden list
locks the headers removed by a migration so they cannot come back unnoticed.
"""

import argparse
import json
import os
import re
import sys

from c_source_scan import SHARED_PRUNE_DIRS

COMPONENTS = {
    "stream_ring": {"datahub.h", "datahub_router.h"},
    "edge_mgmt": {"datahub.h", "datahub_router.h"},
    "edge_mcp": {"datahub.h", "datahub_router.h"},
}

SYSTEM_HEADERS = {"autoconf.h", "wasm_export.h"}

FILE_FORBIDDEN = {
    "components/edge_io/src/protocol_bridge.c": {"datahub.h"},
    "components/edge_io/include/protocol_bridge.h": {"datahub.h"},
    "components/edge_mcp/src/edge_mcp_dispatcher.c": {"datahub.h"},
    "components/edge_mcp/include/edgeos/edge_mcp_dispatcher.h": {"datahub.h"},
}
BASELINE = os.path.join("ci", "baseline", "component_boundary.txt")
MATRIX = os.path.join("ci", "baseline", "architecture_graph.json")
INCLUDE_RE = re.compile(r'^[ \t]*#\s*include\s+"([^"]+)"', re.MULTILINE)


def load_rules(root):
    path = os.path.join(root, MATRIX)
    if not os.path.exists(path):
        return COMPONENTS, FILE_FORBIDDEN, set()
    try:
        with open(path, encoding="utf-8") as handle:
            matrix = json.load(handle)
    except (OSError, ValueError) as error:
        raise SystemExit(f"[COMPONENT_BOUNDARY_GUARD] cannot read {path}: {error}")
    components = {}
    file_forbidden = {}
    for entry in matrix.get("forbidden_headers", []):
        if "component_boundary" not in entry.get("sources", []):
            continue
        if "file" in entry or "files" in entry:
            for path in entry.get("files", [entry.get("file")]):
                file_forbidden.setdefault(path, set()).add(entry["header"])
        elif "component" in entry:
            components.setdefault(entry["component"], set()).add(entry["header"])
    # Reviewed peer allowances live in the authoritative matrix, not a second
    # hand-maintained ledger; the matrix guard validates the same entries.
    matrix_allowed = set()
    for entry in matrix.get("allowed_component_edges", []):
        if entry.get("from_layer") in ("components", "modules") and entry.get(
                "to_layer") in ("components", "modules"):
            matrix_allowed.add((entry.get("from_component"), entry.get("to_component")))
    return components, file_forbidden, matrix_allowed


def header_owners(root):
    owners = {}
    for base in ("modules", "components", "domain", "infra"):
        directory = os.path.join(root, base)
        if not os.path.isdir(directory):
            continue
        for dirpath, dirnames, filenames in os.walk(directory):
            dirnames[:] = [d for d in dirnames if d not in SHARED_PRUNE_DIRS]
            if os.path.basename(dirpath) != "include":
                continue
            rel = os.path.relpath(dirpath, root).replace("\\", "/").split("/")
            owner = rel[2] if len(rel) > 2 and rel[1] == "data_plane" else rel[1]
            if rel[1] in ("drivers", "storage") and len(rel) > 2:
                owner = "edge_infra" if rel[2] == "edge_infra_storage" else rel[2]
            for name in filenames:
                if name.endswith(".h"):
                    owners.setdefault(name, owner)
    shared = os.path.join(root, "sdk", "c", "include")
    for dirpath, dirnames, filenames in os.walk(shared):
        dirnames[:] = [d for d in dirnames if d not in SHARED_PRUNE_DIRS]
        for name in filenames:
            if name.endswith(".h"):
                owners.setdefault(name, "ROOT")
    foundation = os.path.join(root, "foundation", "include")
    for dirpath, dirnames, filenames in os.walk(foundation):
        dirnames[:] = [d for d in dirnames if d not in SHARED_PRUNE_DIRS]
        for name in filenames:
            if name.endswith(".h"):
                owners.setdefault(name, "FOUNDATION")
    return owners


def load_baseline(root):
    path = os.path.join(root, BASELINE)
    if not os.path.exists(path):
        return set()
    allowed = set()
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if line and not line.startswith("#"):
                component, owner = line.split("|", 1)
                allowed.add((component, owner))
    return allowed


def scan(root):
    owners = header_owners(root)
    allowed = load_baseline(root)
    components, file_forbidden, matrix_allowed = load_rules(root)
    violations = []
    pinned = set()

    for component, forbidden in components.items():
        candidates = (
            os.path.join(root, "components", component),
            os.path.join(root, "components", "data_plane", component),
            os.path.join(root, "modules", component),
        )
        base = next((path for path in candidates if os.path.isdir(path)), None)
        if base is None:
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames[:] = [d for d in dirnames if d not in ({".git", "build"} | SHARED_PRUNE_DIRS)]
            for name in filenames:
                if not name.endswith((".c", ".h")):
                    continue
                path = os.path.join(dirpath, name)
                rel = os.path.relpath(path, root)
                with open(path, encoding="utf-8", errors="ignore") as handle:
                    text = handle.read()
                for include in INCLUDE_RE.findall(text):
                    if os.path.exists(os.path.join(dirpath, include)):
                        continue
                    header = os.path.basename(include)
                    if header in SYSTEM_HEADERS or "/" in include:
                        continue
                    if include.startswith(("modules/", "components/", "infra/", "domain/")):
                        parts = include.split("/")
                        owner = parts[2] if parts[1] == "data_plane" else parts[1]
                    else:
                        owner = owners.get(header)
                    if owner is None:
                        violations.append(f"{rel}|{include}|UNRESOLVED")
                    elif owner == component or owner == "FOUNDATION":
                        continue
                    elif header in forbidden:
                        violations.append(f"{rel}|{include}|FORBIDDEN")
                    elif (component, owner) in allowed or (component, owner) in matrix_allowed:
                        pinned.add((component, owner))
                    else:
                        violations.append(f"{rel}|{include}|OWNER:{owner}")

    for rel, forbidden in file_forbidden.items():
        path = os.path.join(root, rel)
        if not os.path.exists(path):
            continue
        with open(path, encoding="utf-8", errors="ignore") as handle:
            text = handle.read()
        for include in INCLUDE_RE.findall(text):
            if os.path.basename(include) in forbidden:
                violations.append(f"{rel}|{include}|FORBIDDEN")

    return violations, pinned


def main():
    parser = argparse.ArgumentParser(description="Check component include boundaries.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)

    violations, pinned = scan(root)
    if violations:
        print("❌ [COMPONENT_BOUNDARY_GUARD] violations:")
        for item in violations:
            print(f"   - {item}")
        return 1

    stale = sorted(load_baseline(root) - pinned)
    if stale:
        print(
            f"⚠️  [COMPONENT_BOUNDARY_GUARD] {len(stale)} baseline entr"
            f"{'y' if len(stale) == 1 else 'ies'} no longer reproduce — delete them:"
        )
        for component, owner in stale:
            print(f"   - {component}|{owner}")

    owners = ", ".join(sorted({owner for _, owner in pinned}))
    print(f"✅ [COMPONENT_BOUNDARY_GUARD] clean. Baseline owners: {owners or 'none'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
