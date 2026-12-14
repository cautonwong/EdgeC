#!/usr/bin/env python3
"""check_foundation_standalone.py - foundation must not depend on targets/.

Two structural rules for POLISH-ARCH Phase A/B:
  1. foundation/ contains no `extern` declaration of mutable process state
     (g_* / s_*). Its archives must link standalone without any
     targets/common/process_state.c (that file no longer exists).
  2. targets/ may not include ANY components/*/src or infra/*/src private
     header: the private-header backdoor ledger is zero by policy, and any
     entry in ci/baseline/foundation_backdoors.txt is rejected
     unconditionally.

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
    if os.path.isfile(baseline_path):
        for line in open(baseline_path, encoding="utf-8"):
            entry = line.strip()
            if entry and not entry.startswith("#"):
                problems.append(f"{BASELINE}: baseline entry '{entry}' is forbidden "
                                "(zero-backdoor policy)")

    for path in _files(root, "targets"):
        text = _strip_comments(open(path, encoding="utf-8", errors="replace").read())
        rel = os.path.relpath(path, root)
        for match in PRIVATE_INCLUDE.finditer(text):
            problems.append(f"{rel}: private-header backdoor '{match.group(1)}' is "
                            "forbidden unconditionally")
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

    # Zero-backdoor ledger: any baseline entry fails, pinned or not.
    import tempfile
    with tempfile.TemporaryDirectory(prefix="foundation-standalone-") as tmp:
        os.makedirs(os.path.join(tmp, "foundation", "src"))
        os.makedirs(os.path.join(tmp, "targets"))
        os.makedirs(os.path.join(tmp, "ci", "baseline"))
        with open(os.path.join(tmp, "foundation", "src", "sample.c"), "w",
                  encoding="utf-8") as handle:
            handle.write(good)
        target = os.path.join(tmp, "targets", "sample.c")
        with open(target, "w", encoding="utf-8") as handle:
            handle.write("int target(void) { return 0; }\n")
        with open(os.path.join(tmp, BASELINE), "w", encoding="utf-8") as handle:
            handle.write("components/edge_core/src/pinned.h\n")
        baseline_only = check_sources(tmp)
        if not any("baseline entry" in problem for problem in baseline_only):
            print(f"❌ {PREFIX} selftest: baseline entry accepted: {baseline_only}")
            return 1

        # ... and a pinned include is still a forbidden backdoor.
        with open(target, "w", encoding="utf-8") as handle:
            handle.write('#include "components/edge_core/src/pinned.h"\n')
        pinned = check_sources(tmp)
        if not any("private-header backdoor" in problem for problem in pinned):
            print(f"❌ {PREFIX} selftest: pinned component include accepted: {pinned}")
            return 1

        # infra/ private headers are forbidden on the same terms.
        infra_include = '#include "infra/crypto/src/private.h"\n'
        with open(target, "w", encoding="utf-8") as handle:
            handle.write(infra_include)
        with open(os.path.join(tmp, BASELINE), "w", encoding="utf-8") as handle:
            handle.write("infra/crypto/src/private.h\n")
        infra = check_sources(tmp)
        if not any("private-header backdoor" in problem for problem in infra):
            print(f"❌ {PREFIX} selftest: pinned infra include accepted: {infra}")
            return 1

        # A clean tree with an empty (comment-only) ledger passes.
        with open(target, "w", encoding="utf-8") as handle:
            handle.write("int target(void) { return 0; }\n")
        with open(os.path.join(tmp, BASELINE), "w", encoding="utf-8") as handle:
            handle.write("# zero backdoors\n")
        if check_sources(tmp):
            print(f"❌ {PREFIX} selftest: clean tree rejected: {check_sources(tmp)}")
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
