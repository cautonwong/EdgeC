#!/usr/bin/env python3
"""Check declared component RAM budgets against built archives.

--selftest replays synthetic nm output; it needs no build and proves both that
coverage instrumentation is excluded and that real writable symbols are still
counted.
"""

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


def archive_sizes_from_nm(output):
    # Sum writable data and bss symbols, not the coverage instrumentation that
    # -DCOVERAGE=ON injects into every translation unit. size(1) only reports
    # section totals, so a coverage build would charge __gcov* counters to the
    # component's RAM budget.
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


def archive_sizes(archive):
    output = subprocess.check_output(
        ["nm", "-S", "-A", "--defined-only", archive], text=True
    )
    return archive_sizes_from_nm(output)


def selftest():
    synthetic = "\n".join([
        "libfake.a:fake.c.o:0000000000000000 0000000000000100 B __gcov0.fake",
        "libfake.a:fake.c.o:0000000000000100 0000000000001000 D __gcov.fake",
        "libfake.a:process_state.c.o:0000000000001100 0000000000002000 B state",
        "libfake.a:fake.c.o:0000000000003100 0000000000000040 R constant",
        "libfake.a:fake.c.o:0000000000003140 0000000000000800 D live_data",
    ])
    got = archive_sizes_from_nm(synthetic)
    if got != 0x800:
        print(f"❌ [COMPONENT_BUDGET] selftest expected 2048 bytes, got {got}")
        return 1
    print("✅ [COMPONENT_BUDGET] selftest passed.")
    return 0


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
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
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
