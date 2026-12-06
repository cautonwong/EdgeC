#!/usr/bin/env python3
"""Shrink-only resource discipline counts for module code.

Modules do not parse environment variables; composition roots and edge_bootstrap
own that. Heap and thread counts are ratchets: they may fall, never rise without
a baseline entry in the same change.
"""

import argparse
import re
import sys
from pathlib import Path

from c_source_scan import SIX_LAYER_ROOTS, iter_layer_files, require_nonempty, skip_subtree

# The reusable layers: composition roots own environment parsing and heap policy.
MODULE_LAYERS = tuple(
    layer for layer in SIX_LAYER_ROOTS if layer in ("foundation", "domain", "components")
)
HEAP = re.compile(r"\b(malloc|calloc|realloc|strdup)\s*\(")
THREAD = re.compile(r"\b(uv_thread_create|pthread_create)\s*\(")
GETENV = re.compile(r"\bgetenv\s*\(")
BASELINE = Path("ci/baseline/resource_discipline.txt")


def module_c_files(root):
    root = str(root)
    files = require_nonempty(
        "RESOURCE_DISCIPLINE",
        (
            Path(path)
            for _rel, path in iter_layer_files(root, MODULE_LAYERS, (".c",))
            if not skip_subtree(path, root)
        ),
    )
    return files


def count(pattern, paths):
    return sum(len(pattern.findall(p.read_text(encoding="utf-8", errors="ignore"))) for p in paths)


def main():
    parser = argparse.ArgumentParser(description="Check module resource discipline counts.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = Path(args.root).resolve()
    files = list(module_c_files(root))
    env_files = [p for p in files if "edge_bootstrap" not in p.parts]
    counts = {
        "getenv_calls": count(GETENV, env_files),
        "heap_calls": count(HEAP, files),
        "thread_creations": count(THREAD, files),
    }
    baseline = {}
    path = root / BASELINE
    if path.exists():
        for line in path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                key, value = line.split("=", 1)
                baseline[key.strip()] = int(value)
    problems = []
    for key, value in counts.items():
        limit = baseline.get(key)
        if limit is None:
            problems.append(f"{key}: no baseline entry (current {value})")
        elif value > limit:
            problems.append(f"{key}: {value} > {limit}")
    if problems:
        print("❌ [RESOURCE_DISCIPLINE] violations:")
        for problem in problems:
            print(f"   - {problem}")
        return 1
    print("✅ [RESOURCE_DISCIPLINE] clean: "
          + ", ".join(f"{key}={value}" for key, value in counts.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
