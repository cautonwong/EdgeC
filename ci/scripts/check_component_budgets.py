#!/usr/bin/env python3
"""Check declared component RAM budgets against built archives."""

import argparse
import glob
import os
import re
import subprocess
import sys

from c_source_scan import NON_TARGET_LAYERS, require_nonempty

# component.meta is declared by the component and adapter layers.
COMPONENT_LAYERS = tuple(
    layer for layer in NON_TARGET_LAYERS if layer in ("components", "infra")
)
META = re.compile(r"^([A-Za-z0-9_]+)=(.*)$")
TARGET = re.compile(r"add_library\(\s*([A-Za-z0-9_]+)")


def load_meta(path):
    data = {}
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            match = META.match(line.strip())
            if match:
                data[match.group(1)] = match.group(2).strip()
    return data


def component_target(component_dir):
    cmake = os.path.join(component_dir, "CMakeLists.txt")
    if not os.path.exists(cmake):
        return None
    with open(cmake, encoding="utf-8") as handle:
        match = TARGET.search(handle.read())
    return match.group(1) if match else None


# The composition root injects its process-state object into every archive via
# edge_common_interface; that RAM is the root's budget, not the component's.
COMPOSITION_STATE_MEMBER = "process_state.c.o"


def archive_sizes(archive):
    # Sum writable data and bss symbols, not the coverage instrumentation that
    # -DCOVERAGE=ON injects into every translation unit. size(1) only reports
    # section totals, so a coverage build would charge __gcov* counters to the
    # component's RAM budget.
    output = subprocess.check_output(
        ["nm", "-S", "-A", "--defined-only", archive], text=True
    )
    total = 0
    for line in output.splitlines():
        parts = line.split()
        if len(parts) < 4:
            continue
        member = parts[0].split(":")[-2]
        if member.endswith(COMPOSITION_STATE_MEMBER):
            continue
        try:
            size = int(parts[1], 16)
        except ValueError:
            continue
        kind = parts[2]
        name = parts[3]
        if "gcov" in name:
            continue
        if kind in ("B", "b", "D", "d", "C"):
            total += size
    return total


def components(root):
    metas = []
    for layer in COMPONENT_LAYERS:
        metas.extend(
            glob.glob(os.path.join(root, layer, "**", "component.meta"), recursive=True)
        )
    for meta_path in require_nonempty("COMPONENT_BUDGET", sorted(metas)):
        rel = os.path.relpath(os.path.dirname(meta_path), root).replace(os.sep, "/")
        yield rel, meta_path


def main():
    parser = argparse.ArgumentParser(description="Check component RAM budgets.")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--build", default="build", help="build directory")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    build = os.path.abspath(args.build)
    problems = []
    for rel, meta_path in components(root):
        component_dir = os.path.dirname(meta_path)
        meta = load_meta(meta_path)
        ram_max = int(meta.get("ram_bytes_max", "0"))
        if ram_max <= 0:
            problems.append(f"{rel}: no RAM budget declared")
            continue
        target = component_target(component_dir)
        if not target:
            problems.append(f"{rel}: no add_library target")
            continue
        archive = os.path.join(build, rel, f"lib{target}.a")
        if not os.path.exists(archive):
            problems.append(f"{rel}: archive missing at {archive}")
            continue
        ram = archive_sizes(archive)
        if ram > ram_max:
            problems.append(f"{rel}: RAM {ram} > {ram_max}")
    if problems:
        print("❌ [COMPONENT_BUDGET] violations:")
        for problem in problems:
            print(f"   - {problem}")
        return 1
    print("✅ [COMPONENT_BUDGET] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
