#!/usr/bin/env python3
"""Removed product reintroduction guard: SmartBox stays out of the tree and build."""

import argparse
import os
import re
import sys

REMOVED_PATHS = (
    "cmd/smart_box",
    "products/smart_box",
    "targets/smart_box",
    "go/cmd/smart-box-gateway",
    "web/products/smart_box",
)
SCAN_FILES = (
    "CMakeLists.txt",
    ".github/workflows/ci.yml",
    "web/package-lock.json",
)
SCAN_DIRS = ("products", "targets", "go")
SKIP_DIRS = {".git", "node_modules", "build", "third-party"}
REMOVED_PRODUCT_RE = re.compile(r"smart[_ -]?box", re.IGNORECASE)


def scan_text(root, rel, violations):
    path = os.path.join(root, rel)
    if not os.path.isfile(path):
        return
    with open(path, encoding="utf-8", errors="ignore") as handle:
        for lineno, line in enumerate(handle, 1):
            if REMOVED_PRODUCT_RE.search(line):
                violations.append(f"{rel}:{lineno}|SmartBox reference")


def scan(root):
    violations = []
    for rel in REMOVED_PATHS:
        if os.path.exists(os.path.join(root, rel)):
            violations.append(f"{rel}|path reintroduced")
    for rel in SCAN_FILES:
        scan_text(root, rel, violations)
    for rel_dir in SCAN_DIRS:
        base = os.path.join(root, rel_dir)
        if not os.path.isdir(base):
            continue
        for dirpath, dirs, files in os.walk(base):
            dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
            for name in files:
                rel = os.path.relpath(os.path.join(dirpath, name), root)
                scan_text(root, rel, violations)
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
