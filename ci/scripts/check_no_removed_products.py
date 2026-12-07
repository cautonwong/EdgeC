#!/usr/bin/env python3
"""Removed product reintroduction guard: SmartBox stays out of the tree and build."""

import argparse
import os
import re
import sys

REMOVED_PATHS = (
    "cmd/smart_box",
    "go/cmd/smart-box-gateway",
    "web/products/smart_box",
)
BUILD_FILES = ("CMakeLists.txt", ".github/workflows/ci.yml")
REMOVED_PRODUCT_RE = re.compile(r"smart[_ -]?box", re.IGNORECASE)


def scan(root):
    violations = []
    for rel in REMOVED_PATHS:
        if os.path.exists(os.path.join(root, rel)):
            violations.append(f"{rel}|path reintroduced")
    for rel in BUILD_FILES:
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            continue
        with open(path, encoding="utf-8", errors="ignore") as handle:
            for lineno, line in enumerate(handle, 1):
                if REMOVED_PRODUCT_RE.search(line):
                    violations.append(f"{rel}:{lineno}|SmartBox reference")
    return violations


def main():
    parser = argparse.ArgumentParser(description="Check removed products stay removed.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)

    violations = scan(root)
    if violations:
        print("❌ [REMOVED_PRODUCT_REINTRODUCED] removed product is back:")
        for item in violations:
            print(f"   - {item}")
        return 1

    print("✅ [REMOVED_PRODUCT_REINTRODUCED] no removed product in the tree, CMake, or CI.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
