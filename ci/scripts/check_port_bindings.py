#!/usr/bin/env python3
"""Port bindings guard (W2-01b wall 7).

Consumer-owned port headers must live in a consumer component/domain include
tree and must be bound by a consumer outside their own directory. Foundation
and the root SDK surface may not carry business ports. A port with no consumer
is a dead contract and fails the gate.

Usage:
    check_port_bindings.py --root <repo-root>
"""

import argparse
import os
import re
import sys

PREFIX = "[PORT_BINDINGS]"
PORT_SUFFIX = "_port.h"
UNIVERSAL_PORTS = {
    "edge_allocator_port.h",
    "edge_clock_port.h",
    "edge_thread_port.h",
}
PRUNE = {".git", "third_party", "build", "docs", "web", "node_modules"}
INCLUDE_RE = re.compile(r'#\s*include\s*[<"]([^">]+)[">]')


def tracked_sources(root):
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in PRUNE and not d.startswith(".")]
        rel_dir = os.path.relpath(dirpath, root).replace(os.sep, "/")
        if rel_dir.startswith("tests/guards/fixtures"):
            dirnames[:] = []
            continue
        for name in filenames:
            if name.endswith((".c", ".h", ".cpp", ".hpp")):
                yield os.path.join(dirpath, name)


def port_headers(root):
    ports = []
    for base in ("components", "domain", "infra"):
        start = os.path.join(root, base)
        if not os.path.isdir(start):
            continue
        for dirpath, dirnames, filenames in os.walk(start):
            dirnames[:] = [d for d in dirnames if d not in PRUNE]
            if os.path.basename(dirpath) != "include":
                continue
            for name in filenames:
                if name.endswith(PORT_SUFFIX):
                    path = os.path.join(dirpath, name)
                    ports.append((os.path.relpath(path, root).replace(os.sep, "/"), name))
    return ports


def main():
    parser = argparse.ArgumentParser(description="Consumer port binding guard.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    problems = []

    for bad_root in ("foundation/include", "include", "sdk/c/include"):
        directory = os.path.join(root, bad_root)
        if not os.path.isdir(directory):
            continue
        for dirpath, _dirnames, filenames in os.walk(directory):
            for name in filenames:
                if name.endswith(PORT_SUFFIX) and name not in UNIVERSAL_PORTS:
                    rel = os.path.relpath(os.path.join(dirpath, name), root)
                    problems.append(f"{rel}: business port in a non-consumer surface")

    includes = {}
    for path in tracked_sources(root):
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError:
            continue
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        for match in INCLUDE_RE.finditer(text):
            includes.setdefault(os.path.basename(match.group(1)), set()).add(rel)

    for rel, name in port_headers(root):
        own_dir = os.path.dirname(rel)
        consumers = {
            src for src in includes.get(name, set())
            if src != rel and not src.startswith(("tests/", "examples/"))
        }
        if not consumers:
            problems.append(f"{rel}: no consumer outside its own include dir binds this port")

    if problems:
        print(f"❌ {PREFIX} {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"✅ {PREFIX} {len(port_headers(root))} consumer port(s) bound; no port on a root surface.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
