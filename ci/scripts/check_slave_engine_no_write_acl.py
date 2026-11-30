#!/usr/bin/env python3
"""D-20: the slave engine is transport; per-point write authorization is not its job.

`slave_engine.c` used to expose `_slave_is_write_allowed(tag_id)`: it ignored the
tag, returned true, and ran after the driver's response was already sent. It was
an always-open gate on a path no production driver uses (all production slave
drivers are request-native). Authorization must sit where a denial can still be
encoded in the response: the protocol driver's per-point ACL (698 Class 20) or
the product `accept*` port, which returns EDGE_SLAVE_SRC_DENIED before the
response is built.

This guard keeps the engine from growing a write-ACL decision again, by name or
by the `static bool fn(uint32_t)` shape that hides it behind a new name.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from c_source_scan import strip_comments

GUARD_NAME = "SLAVE_ENGINE_WRITE_ACL"
TARGET = os.path.join("modules", "edge_io", "src", "engines", "slave_engine.c")
# Identifiers that carry a write-authorization decision into the engine.
AUTH_IDENT = re.compile(
    r"\b\w*(?:is_write_allowed|write_allowed|authorize_write|can_write|"
    r"write_permitted|write_acl)\w*\b"
)
# The old hook's shape: a boolean decision keyed only by a uint32 tag.
TAG_BOOL_FN = re.compile(r"\bstatic\s+bool\s+(\w+)\s*\(\s*uint32_t\b")


def check(root):
    path = os.path.join(root, TARGET)
    if not os.path.exists(path):
        return [f"{TARGET}: target missing; update this guard if the slave engine moved"]
    with open(path, encoding="utf-8", errors="replace") as handle:
        lines = strip_comments(handle.read()).splitlines()

    violations = []
    for idx, line in enumerate(lines, 1):
        match = AUTH_IDENT.search(line)
        if match:
            violations.append(
                f"{TARGET}:{idx}: `{match.group(0)}` in the slave engine; per-point "
                "write authorization belongs in the protocol driver ACL or the product "
                "accept port (D-20)"
            )
            continue
        match = TAG_BOOL_FN.search(line)
        if match:
            violations.append(
                f"{TARGET}:{idx}: static bool {match.group(1)}(uint32_t) in the slave "
                "engine; the engine is transport-only, authorize before the response "
                "in the driver ACL or product accept port (D-20)"
            )
    return violations


def main():
    parser = argparse.ArgumentParser(description="Slave engine write-ACL boundary guard")
    parser.add_argument("--root", required=True)
    args = parser.parse_args()

    violations = check(args.root)
    if violations:
        print(f"❌ [{GUARD_NAME}] {len(violations)} violation(s):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print(f"✅ [{GUARD_NAME}] slave engine is transport-only")
    return 0


if __name__ == "__main__":
    sys.exit(main())
