#!/usr/bin/env python3
"""check_foundation_standalone.py - foundation must not depend on targets/.

Two structural rules for POLISH-ARCH Phase A:
  1. foundation/ contains no `extern` declaration of mutable process state
     (g_* / s_*). Its archives must link standalone without
     targets/common/process_state.c.
  2. targets/ may not add new private-header backdoors into
     components/*/src or infra/*/src; the Phase A baseline pins the existing
     eight and the ratchet forbids growth.

With --build, nm -u over the six foundation archives also rejects any
undefined g_* / s_* symbol.
"""

import argparse
import os
import re
import subprocess
import sys

STATE_EXTERN = re.compile(r"^\s*extern\s+[^;]*\b([gs]_[A-Za-z0-9_]*)\b", re.MULTILINE)
PRIVATE_INCLUDE = re.compile(r'#\s*include\s+"((?:components|infra)/[^"]*/src/[^"]*)"')
BASELINE = os.path.join("ci", "baseline", "foundation_backdoors.txt")
ARCHIVES = ("libedge_foundation.a", "libedge_log.a", "libedge_codec.a",
            "libedge_netbuf.a", "libedge_crypto.a", "libedge_math.a")
PREFIX = "[FOUNDATION_STANDALONE]"
SKIP = ("third-party", ".git", "build", ".local")


def _files(root, tree):
    base = os.path.join(root, tree)
    if not os.path.isdir(base):
        return
    for dirpath, dirnames, filenames in os.walk(base):
        dirnames[:] = [d for d in dirnames if d not in SKIP]
        for name in filenames:
            if name.endswith((".c", ".h")):
                yield os.path.join(dirpath, name)


def _strip_comments(text):
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.DOTALL)


def check_sources(root):
    problems = []
    for path in _files(root, "foundation"):
        text = _strip_comments(open(path, encoding="utf-8", errors="replace").read())
        rel = os.path.relpath(path, root)
        for match in STATE_EXTERN.finditer(text):
            problems.append(f"{rel}: extern process state '{match.group(1)}'")

    baseline_path = os.path.join(root, BASELINE)
    baseline = set()
    if os.path.isfile(baseline_path):
        baseline = {line.strip() for line in open(baseline_path, encoding="utf-8")
                    if line.strip() and not line.startswith("#")}
    for path in _files(root, "targets"):
        text = _strip_comments(open(path, encoding="utf-8", errors="replace").read())
        rel = os.path.relpath(path, root)
        for match in PRIVATE_INCLUDE.finditer(text):
            if match.group(1) not in baseline:
                problems.append(f"{rel}: new private-header backdoor '{match.group(1)}'")
    return problems


def check_build(root, build):
    problems = []
    for archive in ARCHIVES:
        matches = []
        for dirpath, _, filenames in os.walk(build):
            if archive in filenames:
                matches.append(os.path.join(dirpath, archive))
        if not matches:
            problems.append(f"{archive}: not found under {build}")
            continue
        for path in matches:
            result = subprocess.run(["nm", "-u", path], capture_output=True, text=True)
            if result.returncode != 0:
                problems.append(f"{path}: nm failed")
                continue
            for line in result.stdout.splitlines():
                symbol = line.split()[-1] if line.split() else ""
                if re.match(r"^[gs]_[A-Za-z0-9_]+$", symbol):
                    problems.append(f"{os.path.relpath(path, root)}: undefined state '{symbol}'")
    return problems


def selftest():
    good = "void f(void) {}\n"
    bad_extern = "extern int g_state;\nvoid f(void) { g_state = 1; }\n"
    bad_include = '#include "components/edge_core/src/private.h"\n'
    if STATE_EXTERN.search(_strip_comments(good)) or not STATE_EXTERN.search(bad_extern):
        print(f"❌ {PREFIX} selftest: extern rule mismatch")
        return 1
    if PRIVATE_INCLUDE.search(_strip_comments(good)) or not PRIVATE_INCLUDE.search(bad_include):
        print(f"❌ {PREFIX} selftest: include rule mismatch")
        return 1
    print(f"✅ {PREFIX} selftest passed.")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    parser.add_argument("--build")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    root = os.path.abspath(args.root)
    problems = check_sources(root)
    if args.build:
        problems.extend(check_build(root, os.path.abspath(args.build)))
    if problems:
        print(f"❌ {PREFIX} violations:")
        for problem in problems:
            print("  - " + problem)
        return 1
    print(f"✅ {PREFIX} clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
