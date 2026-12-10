#!/usr/bin/env python3
"""check_dlt698_decode_arena.py - decode arenas must outlive the decode call.

dlt698_decode_data() fills res->val.container.items with pointers into the
caller-provided item_pool. An inline compound literal such as
(dlt698_data_t[64]){0} has a lifetime limited to its enclosing statement
(C11 6.5.2.5p5), so container items point at dead stack storage once the
if/statement finishes. Callers must pass a named local pool declared in the
same block as the result.
"""

import argparse
import os
import re
import sys

INLINE = re.compile(
    r"dlt698_decode_data\s*\([^;]*?\(\s*dlt698_data_t\s*\[", re.DOTALL)
SKIP = ("third-party", ".git", "build", ".local")


def _sources(root):
    for base, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in SKIP]
        for name in files:
            if name.endswith((".c", ".h")):
                yield os.path.join(base, name)


def scan_text(text):
    problems = []
    for match in INLINE.finditer(text):
        line = text.count("\n", 0, match.start()) + 1
        problems.append(
            f"line {line}: inline compound-literal arena passed to dlt698_decode_data")
    return problems


def scan(root):
    problems = []
    for path in _sources(root):
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        if rel.startswith("tests/guards/fixtures/"):
            continue
        for problem in scan_text(text):
            problems.append(f"{rel}: {problem}")
    return problems


def selftest():
    good = """
void ok(const unsigned char *b, unsigned n) {
    dlt698_data_t res;
    dlt698_data_t pool[64] = {0};
    uint16_t off = 0;
    if (dlt698_decode_data(b, n, &off, &res, pool, 64) != 0) return;
}
"""
    bad = """
void bad(const unsigned char *b, unsigned n) {
    dlt698_data_t res;
    uint16_t off = 0;
    if (dlt698_decode_data(b, n, &off, &res, (dlt698_data_t[64]){0}, 64) != 0) return;
}
"""
    cases = [(good, False), (bad, True)]
    for text, expect in cases:
        got = scan_text(text)
        if bool(got) != expect:
            print(f"❌ [DLT698_DECODE_ARENA] selftest mismatch: {got}")
            return 1
    print("✅ [DLT698_DECODE_ARENA] selftest passed.")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    problems = scan(os.path.abspath(args.root))
    if problems:
        print("❌ [DLT698_DECODE_ARENA] violations:")
        for problem in problems:
            print("   - " + problem)
        return 1
    print("✅ [DLT698_DECODE_ARENA] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
