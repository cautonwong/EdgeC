#!/usr/bin/env python3
"""W2-02: declarative DL/T 698.45 registry drift guard.

The single source of truth is `targets/dcu/mappings/dcu_698_registry.yaml`.
`hx schema gen` must reproduce `targets/dcu/generated/*.h` byte-for-byte; any
manual edit to a generated header (or a stale/missing artifact) fails here.
`hx schema self-check` runs the schema compiler's own positive/negative fixtures.
"""
import argparse
import os
import shutil
import subprocess
import sys

TAG = "[DCU_698_REGISTRY]"
REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def find_hx(root):
    candidates = [
        os.path.join(root, ".local", "linux-x86_64", "bin", "hx"),
        os.path.join(REPO_ROOT, ".local", "linux-x86_64", "bin", "hx"),
    ]
    found = shutil.which("hx")
    if found:
        candidates.append(found)
    for path in candidates:
        if path and os.path.isfile(path) and os.access(path, os.X_OK):
            return path
    return None


def run(cmd):
    proc = subprocess.run(cmd, capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    mappings = os.path.join(root, "targets", "dcu", "mappings")
    generated = os.path.join(root, "targets", "dcu", "generated")
    if not os.path.isdir(mappings) or not os.path.isdir(generated):
        print(f"{TAG} missing {mappings} or {generated}")
        return 1
    hx = find_hx(root)
    if not hx:
        print(f"{TAG} hx binary not found (.local/linux-x86_64/bin/hx)")
        return 1
    rc, out = run([hx, "schema", "self-check"])
    if rc != 0:
        print(f"{TAG} hx schema self-check failed:\n{out}")
        return 1
    rc, out = run([hx, "schema", "verify", mappings, "-o", generated, "--strict-stale"])
    if rc != 0:
        print(f"{TAG} generated registry drift (YAML vs C headers):\n{out}")
        return 1
    print(f"{TAG} declarative 698 registry verified ({os.path.relpath(mappings, root)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
