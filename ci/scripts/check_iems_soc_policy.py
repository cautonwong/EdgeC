#!/usr/bin/env python3
"""W2-03: exactly one IEMS SOC policy source.

Fails when:
  1. domain/iems_ess/include/iems_soc_policy.h is missing or does not declare
     the five-field iems_soc_policy_t;
  2. more than one header declares `} iems_soc_policy_t;` (a duplicate type);
  3. domain/iems_ess/src or targets/iems/app assigns a SOC percentage field one
     of the four legacy literals (5/10/95/98). Those numbers may live only in
     iems_soc_policy.h/.c.
"""

import argparse
import glob
import os
import re
import sys

POLICY_HEADER = os.path.join("domain", "iems_ess", "include", "iems_soc_policy.h")
FIELDS = ("hard_min_pct", "hard_max_pct", "soft_min_pct", "soft_max_pct", "keep_target_pct")
TYPE_DEF_RE = re.compile(r"}\s*iems_soc_policy_t\s*;")
SOC_LITERAL_RE = re.compile(
    r"\b(?:soc[a-z_]*|[A-Za-z_]*SOC[a-z_]*)\s*=\s*(?:5|10|95|98)(?:\.0)?\s*[;,)]"
)
COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
SCAN_DIRS = (
    os.path.join("domain", "iems_ess", "src"),
    os.path.join("targets", "iems", "app"),
)


def strip_comments(text):
    return COMMENT_RE.sub("", text)


def scan(root):
    problems = []
    header = os.path.join(root, POLICY_HEADER)
    if not os.path.isfile(header):
        problems.append(f"{POLICY_HEADER}: missing (single SOC policy source)")
        return problems
    text = open(header, encoding="utf-8", errors="replace").read()
    if not TYPE_DEF_RE.search(text):
        problems.append(f"{POLICY_HEADER}: no `}} iems_soc_policy_t;` definition")
    for field in FIELDS:
        if field not in text:
            problems.append(f"{POLICY_HEADER}: missing field {field}")

    duplicate_defs = 0
    for path in glob.glob(os.path.join(root, "**", "*.h"), recursive=True):
        rel = os.path.relpath(path, root)
        if rel.startswith(("tests/guards", "third-party")):
            continue
        if TYPE_DEF_RE.search(open(path, encoding="utf-8", errors="replace").read()):
            duplicate_defs += 1
    if duplicate_defs > 1:
        problems.append(f"{duplicate_defs} headers define iems_soc_policy_t (want 1)")

    for base in SCAN_DIRS:
        for path in sorted(glob.glob(os.path.join(root, base, "**", "*.c"), recursive=True)):
            rel = os.path.relpath(path, root)
            body = strip_comments(open(path, encoding="utf-8", errors="replace").read())
            for match in SOC_LITERAL_RE.finditer(body):
                line = body.count("\n", 0, match.start()) + 1
                problems.append(f"{rel}:{line}: legacy SOC literal in {match.group(0)!r}")
    return problems


def main():
    parser = argparse.ArgumentParser(description="Check the one IEMS SOC policy source.")
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    problems = scan(os.path.abspath(args.root))
    if not problems:
        print("✅ [IEMS_SOC_POLICY] one policy source; no duplicated SOC limit literals")
        return 0
    print("❌ [IEMS_SOC_POLICY] SOC policy violations:")
    for problem in problems:
        print(f"   {problem}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
