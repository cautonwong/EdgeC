#!/usr/bin/env python3
"""check_codeowners.py - every .github/CODEOWNERS rule must point at a real path.

Rules that name a path that no longer exists silently protect nothing. For
wildcard patterns the static prefix before the first wildcard is checked.
Patterns whose static prefix is empty (the global ``*`` default) are skipped.
"""

import argparse
import os
import sys

MARKER = "CODEOWNERS_PATH_MISSING"
WILDCARD_CHARS = "*?["


def static_prefix(pattern):
    pattern = pattern.strip()
    if not pattern:
        return ""
    pattern = pattern.lstrip("/")
    cut = len(pattern)
    for char in WILDCARD_CHARS:
        index = pattern.find(char)
        if index != -1 and index < cut:
            cut = index
    prefix = pattern[:cut].rstrip("/")
    return prefix


def check(root):
    path = os.path.join(root, ".github", "CODEOWNERS")
    if not os.path.isfile(path):
        return [f"{MARKER}: .github/CODEOWNERS is missing"], 0
    violations = []
    checked = 0
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line_no, raw in enumerate(handle, 1):
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            tokens = line.split()
            pattern = tokens[0]
            prefix = static_prefix(pattern)
            if not prefix:
                continue
            checked += 1
            target = os.path.join(root, prefix)
            if not os.path.exists(target):
                violations.append(
                    f"{MARKER}: .github/CODEOWNERS:{line_no}: rule {pattern!r} "
                    f"points at missing path {prefix!r}"
                )
    return violations, checked


def main():
    parser = argparse.ArgumentParser(description="CODEOWNERS path existence guard")
    parser.add_argument("--root", default=".", help="Repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    violations, checked = check(root)
    if violations:
        print(f"❌ [CODEOWNERS] {len(violations)} violation(s) ({checked} rule path(s) checked):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print(f"✅ [CODEOWNERS] {checked} rule path(s) exist")
    return 0


if __name__ == "__main__":
    sys.exit(main())
