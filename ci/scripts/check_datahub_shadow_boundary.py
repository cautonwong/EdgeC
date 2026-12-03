#!/usr/bin/env python3
"""check_datahub_shadow_boundary.py - DataHub shadow access is legacy-only.

DataHub's remaining product role is bulk transport: ``datahub_publish`` and the
ring/REF paths. The shadow API (``datahub_read_shadow``, ``datahub_write_shadow``
and their ``_device``/``_idx`` variants) is the legacy latest-value carrier; the
product point store is the truth. A new direct shadow read or write outside the
DataHub core and its bridges deepens the migration debt.

Allowed: modules/edge_core (implementation and core consumers) and
adapters/datahub_bridges. Every other call site is pinned in
ci/baseline/datahub_shadow_boundary.txt, a shrinking ratchet.
"""

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c_source_scan

SCAN_DIRS = ("cmd", "modules", "adapters", "foundation", "sdk")
SOURCE_EXTS = (".c", ".h")
ALLOWED_PREFIXES = ("modules/edge_core/", "adapters/datahub_bridges/")
SKIP_DIRS = {"tests", "examples", "third-party", "build", ".git", "docs", "web", "go"}
SHADOW_CALL = re.compile(r"\b(datahub_(?:read|write)_shadow(?:_device|_idx)?)\s*\(")
BASELINE = os.path.join("ci", "baseline", "datahub_shadow_boundary.txt")
MARKER = "DATAHUB_SHADOW_BOUNDARY"
BASELINE_HEADER = (
    "# Shrinking ratchet: legacy direct DataHub shadow calls outside",
    "# modules/edge_core and adapters/datahub_bridges. Fix the code, then rerun",
    "# with --update-baseline; entries may only disappear.",
)


def scan_file(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = c_source_scan.strip_comments(handle.read())
    for match in SHADOW_CALL.finditer(text):
        yield match.group(1), text.count("\n", 0, match.start()) + 1


def scan(root):
    root = os.path.abspath(root)
    found = {}
    for sub in SCAN_DIRS:
        base = os.path.join(root, sub)
        if not os.path.isdir(base):
            continue
        for cur_root, dirs, files in os.walk(base):
            dirs[:] = sorted(
                d for d in dirs
                if d not in SKIP_DIRS and d not in c_source_scan.SHARED_PRUNE_DIRS
            )
            if c_source_scan.skip_subtree(cur_root, root):
                dirs[:] = []
                continue
            for name in sorted(files):
                if not name.endswith(SOURCE_EXTS):
                    continue
                full = os.path.join(cur_root, name)
                rel = os.path.relpath(full, root).replace(os.sep, "/")
                if rel.startswith(ALLOWED_PREFIXES):
                    continue
                for symbol, line in scan_file(full):
                    found.setdefault((rel, symbol), []).append(line)
    return found


def load_baseline(path):
    entries = set()
    problems = []
    if not os.path.exists(path):
        return entries, problems
    with open(path, encoding="utf-8") as handle:
        for lineno, raw in enumerate(handle, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split("|")
            if len(parts) != 2 or not all(parts):
                problems.append(f"{path}:{lineno}: expected <path>|<symbol>")
                continue
            entries.add((parts[0], parts[1]))
    return entries, problems


def write_baseline(path, found):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("\n".join(BASELINE_HEADER) + "\n")
        for rel, symbol in sorted(found):
            handle.write(f"{rel}|{symbol}\n")


def main():
    parser = argparse.ArgumentParser(
        description="Direct DataHub shadow calls belong to modules/edge_core "
                    "and adapters/datahub_bridges")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--update-baseline", action="store_true",
                        help="rewrite the shrinking ratchet from the current tree")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    baseline_path = os.path.join(root, BASELINE)
    found = scan(root)

    if args.update_baseline:
        write_baseline(baseline_path, found)
        print(f"📝 [{MARKER}] baseline written: {len(found)} legacy call site(s)")
        return 0

    known, problems = load_baseline(baseline_path)
    for rel, symbol in sorted(key for key in found if key not in known):
        for line in found[(rel, symbol)]:
            problems.append(
                f"{rel}:{line}: `{symbol}` is a direct DataHub shadow call outside "
                "modules/edge_core and adapters/datahub_bridges; bulk goes through "
                "datahub_publish")
    for rel, symbol in sorted(known - set(found)):
        problems.append(
            f"{BASELINE}: stale entry `{rel}|{symbol}`; the call is gone, shrink the "
            "ratchet with --update-baseline")

    if problems:
        print(f"❌ [{MARKER}] {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(
        f"✅ [{MARKER}] clean: {len(found)} legacy call site(s) pinned outside the "
        "allowed paths; datahub_publish is not flagged.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
