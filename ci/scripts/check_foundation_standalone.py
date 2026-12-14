#!/usr/bin/env python3
"""check_foundation_standalone.py - foundation must not depend on targets/.

Two structural rules for POLISH-ARCH Phase A:
  1. foundation/ contains no `extern` declaration of mutable process state
     (g_* / s_*). Its archives must link standalone without
     targets/common/process_state.c.
  2. targets/ may not add new private-header backdoors into
     components/*/src or infra/*/src; the ratchet baseline pins the existing
     four component entries and forbids growth. infra/ is a zero-backdoor
     layer: any targets/ include of an infra/*/src header and any infra/
     entry in the baseline is rejected unconditionally. An entry that no
     targets/ file includes any more is stale and must be deleted (a pinned
     header that stopped being a backdoor must not stay in the ledger).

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
    used = set()
    for path in _files(root, "targets"):
        text = _strip_comments(open(path, encoding="utf-8", errors="replace").read())
        rel = os.path.relpath(path, root)
        for match in PRIVATE_INCLUDE.finditer(text):
            used.add(match.group(1))
            if match.group(1).startswith("infra/"):
                # infra/ must stay free of composition-root backdoors: no
                # baseline entry may ever pin one.
                problems.append(f"{rel}: infra/ private-header backdoor "
                                f"'{match.group(1)}' is forbidden unconditionally")
            elif match.group(1) not in baseline:
                problems.append(f"{rel}: new private-header backdoor '{match.group(1)}'")
    for entry in sorted(baseline):
        if entry.startswith("infra/"):
            problems.append(f"{BASELINE}: infra/ entry '{entry}' is forbidden "
                            "(infra/ must stay zero-backdoor)")
    for stale in sorted(baseline - used):
        if stale.startswith("infra/"):
            continue  # already reported as a forbidden infra/ entry
        problems.append(f"{BASELINE}: stale baseline entry '{stale}' "
                        "(no targets/ include; delete it)")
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

    # 陈旧 baseline：pinned header 已不再被 targets/ include 时必须失败。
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
            handle.write("components/edge_core/src/stale.h\n")
        stale = check_sources(tmp)
        if not any("stale baseline entry" in problem for problem in stale):
            print(f"❌ {PREFIX} selftest: stale baseline entry accepted: {stale}")
            return 1
        with open(target, "w", encoding="utf-8") as handle:
            handle.write('#include "components/edge_core/src/stale.h"\n')
        if check_sources(tmp):
            print(f"❌ {PREFIX} selftest: pinned include rejected: {check_sources(tmp)}")
            return 1

        # infra/ is zero-backdoor: a pinned infra include is still rejected.
        infra_include = '#include "infra/crypto/src/private.h"\n'
        with open(target, "w", encoding="utf-8") as handle:
            handle.write(infra_include)
        with open(os.path.join(tmp, BASELINE), "w", encoding="utf-8") as handle:
            handle.write("infra/crypto/src/private.h\n")
        infra = check_sources(tmp)
        if not any("infra/ private-header backdoor" in problem for problem in infra):
            print(f"❌ {PREFIX} selftest: pinned infra include accepted: {infra}")
            return 1
        # ... and an infra/ baseline entry is rejected on its own.
        with open(target, "w", encoding="utf-8") as handle:
            handle.write("int target(void) { return 0; }\n")
        infra_baseline = check_sources(tmp)
        if not any("infra/ entry" in problem for problem in infra_baseline):
            print(f"❌ {PREFIX} selftest: infra baseline entry accepted: {infra_baseline}")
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
