#!/usr/bin/env python3
"""Reject active manuals that still instruct the retired global-contract workflow.

ADR-0010 retired the global contract compiler, global contract YAML and global
TagID scheme.  Developer manuals must teach the product-autonomous workflow
(product point model, hx edge_point_mapping, tools/scaffold.py), not the dead
one.  This grep gate scans docs/manuals/ for instructions that would send a
secondary developer back to the archived tooling.
"""

import argparse
import glob
import os
import re
import sys

MARKER = "LEGACY_CONTRACT_DOC"

# Operational instructions / identifiers from the retired global contract flow.
# Conceptual mentions of the architecture in ADR links are not matched unless
# they name an archived command/path/token.
BANNED = (
    (re.compile(r"contract-compiler(?:-v2)?", re.IGNORECASE), "retired contract compiler"),
    (re.compile(r"\blint-contract\b", re.IGNORECASE), "retired contract linter command"),
    (re.compile(r"\bedge_add_contract\b"), "retired CMake contract helper"),
    (re.compile(r"contracts/products\b"), "retired global product contract directory"),
    (re.compile(r"contracts/bindings\b"), "retired global bindings directory"),
    (re.compile(r"contracts/schema/domains\b"), "retired global schema domains"),
    (re.compile(r"\bTagID\b"), "retired global numeric TagID pool"),
    (re.compile(r"\bCDD\b"), "retired contract-driven development workflow"),
    (re.compile(r"契约驱动开发"), "retired contract-driven development workflow"),
    (re.compile(r"edge-cli\s+create-product", re.IGNORECASE), "archived contract scaffold command"),
    (re.compile(r"edge-cli\s+migrate", re.IGNORECASE), "old contract migration instruction"),
)

SCAN_GLOBS = ("docs/manuals/**/*.md",)


def scan(root):
    files = []
    violations = []
    for pattern in SCAN_GLOBS:
        for path in sorted(glob.glob(os.path.join(root, pattern), recursive=True)):
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            files.append(rel)
            with open(path, encoding="utf-8", errors="replace") as handle:
                for lineno, line in enumerate(handle, 1):
                    for regex, reason in BANNED:
                        match = regex.search(line)
                        if match:
                            violations.append((rel, lineno, match.group(0), reason))
    return files, violations


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    files, violations = scan(root)
    if not files:
        print(f"❌ [{MARKER}] vacuous scan: no docs/manuals/*.md under {root}")
        return 1
    if violations:
        print(f"❌ [{MARKER}] {len(violations)} legacy contract instruction(s):")
        for rel, line, token, reason in violations:
            print(f"  - {rel}:{line}: {MARKER}: {reason} [{token}]")
        return 1
    print(f"✅ [LEGACY_CONTRACT_DOC] clean: {len(files)} manual file(s), 0 retired contract instructions")
    return 0


if __name__ == "__main__":
    sys.exit(main())
