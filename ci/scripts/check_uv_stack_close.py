#!/usr/bin/env python3
"""check_uv_stack_close.py - uv handles must outlive async uv_close.

libuv dereferences a handle until its close callback runs, so a stack
uv_*_t local passed to uv_close is a use-after-return. The same class of bug
hides behind `(uv_close_cb)free`, which types away an incompatible callback
and frees the handle without libuv's knowledge. Both are banned repo-wide.
"""

import argparse
import os
import re
import sys

UV_TYPES = ("tcp", "pipe", "timer", "signal", "poll", "async", "udp", "idle", "prepare",
            "check", "fs_event", "fs_poll", "process", "tty", "udp")
LOCAL = re.compile(r"^\s*uv_(?:" + "|".join(UV_TYPES) + r")_t\s+([A-Za-z_]\w*)\s*[;=]",
                   re.MULTILINE)
CLOSE = re.compile(r"uv_close\s*\([^;]*?&\s*([A-Za-z_]\w*)")
CAST_FREE = re.compile(r"\(uv_close_cb\)\s*free\b")
SKIP = ("third-party", ".git", "build", ".local")


def _sources(root):
    for base, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in SKIP]
        for name in files:
            if name.endswith((".c", ".h")):
                yield os.path.join(base, name)


def scan_text(text):
    problems = []
    locals_ = set(LOCAL.findall(text))
    for match in CLOSE.finditer(text):
        var = match.group(1)
        if var in locals_:
            problems.append(f"uv_close on stack-local handle '{var}'")
    for match in CAST_FREE.finditer(text):
        line = text.count("\n", 0, match.start()) + 1
        problems.append(f"line {line}: (uv_close_cb)free cast")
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
    good = '''
#include <uv.h>
void ok(uv_loop_t *loop, uv_stream_t *server) {
    uv_tcp_t *client = calloc(1, sizeof(*client));
    uv_tcp_init(loop, client);
    uv_close((uv_handle_t *)client, on_close);
}
int on_close(uv_handle_t *h) { free(h); return 0; }
'''
    bad_stack = '''
#include <uv.h>
void bad(uv_loop_t *loop) {
    uv_tcp_t local;
    uv_tcp_init(loop, &local);
    uv_close((uv_handle_t *)&local, NULL);
}
'''
    bad_cast = '''
#include <uv.h>
void bad(uv_handle_t *h) {
    uv_close(h, (uv_close_cb)free);
}
'''
    cases = [(good, False), (bad_stack, True), (bad_cast, True)]
    for text, expect in cases:
        got = scan_text(text)
        if bool(got) != expect:
            print(f"❌ [UV_STACK_CLOSE] selftest mismatch: {got}")
            return 1
    print("✅ [UV_STACK_CLOSE] selftest passed.")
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
        print("❌ [UV_STACK_CLOSE] violations:")
        for problem in problems:
            print("   - " + problem)
        return 1
    print("✅ [UV_STACK_CLOSE] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
