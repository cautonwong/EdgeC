#!/usr/bin/env python3
"""Product build graph guard: no test doubles or test sources in a product."""

import argparse
import glob
import os
import re
import sys

from c_source_scan import SIX_LAYER_ROOTS, require_nonempty

FORBIDDEN = ("fake_ports", "tests/", "mock", "demo_stub")
# products/ and targets/ are the composition-root layers.
COMPOSITION_LAYERS = SIX_LAYER_ROOTS[:2]
BLOCK_RE = re.compile(
    r"target_(?:link_libraries|sources)\s*\((.*?)\)", re.MULTILINE | re.DOTALL
)


def scan(root):
    violations = []
    cmakes = []
    for layer in COMPOSITION_LAYERS:
        cmakes.extend(
            glob.glob(os.path.join(root, layer, "**", "CMakeLists.txt"), recursive=True)
        )
    for cmake in require_nonempty("PRODUCT_BUILD_GRAPH_GUARD", sorted(cmakes)):
        rel = os.path.relpath(cmake, root).replace(os.sep, "/")
        with open(cmake, encoding="utf-8", errors="ignore") as handle:
            text = handle.read()
        for block in BLOCK_RE.findall(text):
            for token in FORBIDDEN:
                if token in block:
                    violations.append(f"{rel}|{token}")
    return violations


def main():
    parser = argparse.ArgumentParser(description="Check product link graphs for test doubles.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)

    violations = scan(root)
    if violations:
        print("❌ [PRODUCT_BUILD_GRAPH_GUARD] violations:")
        for item in violations:
            print(f"   - {item}")
        return 1

    print("✅ [PRODUCT_BUILD_GRAPH_GUARD] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
