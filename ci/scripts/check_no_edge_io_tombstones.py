#!/usr/bin/env python3
"""D-56: the one-line DCU tombstones under components/edge_io/src must not return.

Five files there held a `// moved to /workspaces/...` comment left behind when
the DCU sources moved to targets/dcu/app. They are not modules, no build file lists
them, and the absolute path made the source tree non-relocatable. This guard
fails when any path comes back, when edge_io sources carry an absolute
`/workspaces/` path again, or when tests/*.c hardcode `/workspaces/edgeos/`.
"""
import argparse
import os
import sys

GUARD_NAME = "EDGE_IO_TOMBSTONE"
SRC = os.path.join("components", "edge_io", "src")
TESTS_SRC = "tests"
TOMBSTONES = (
    "dcu_poller.c",
    "dcu_dynamic_poller.c",
    "dcu_inventory.c",
    "dcu_router.c",
    "dcu_storage.c",
)


def check(root):
    base = os.path.join(root, SRC)
    if not os.path.isdir(base):
        return [f"{SRC}: missing; update this guard if edge_io moved (D-56)"]
    violations = []
    for name in TOMBSTONES:
        if os.path.exists(os.path.join(base, name)):
            violations.append(f"{SRC}/{name}: tombstone file is back (D-56)")
    for dirpath, dirs, files in os.walk(base):
        dirs[:] = sorted(d for d in dirs if not d.startswith("."))
        for name in sorted(files):
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, base).replace(os.sep, "/")
            if rel in TOMBSTONES:
                continue  # already reported above
            try:
                with open(path, encoding="utf-8", errors="ignore") as handle:
                    text = handle.read()
            except OSError:
                continue
            if "/workspaces/" in text:
                shown = os.path.relpath(path, root).replace(os.sep, "/")
                violations.append(f"{shown}: absolute /workspaces/ path in edge_io (D-56)")
    return violations


def check_test_workspace_paths(root):
    base = os.path.join(root, TESTS_SRC)
    if not os.path.isdir(base):
        return []
    violations = []
    for name in sorted(os.listdir(base)):
        if not name.endswith(".c"):
            continue
        path = os.path.join(base, name)
        if not os.path.isfile(path):
            continue
        try:
            with open(path, encoding="utf-8", errors="ignore") as handle:
                text = handle.read()
        except OSError:
            continue
        if "/workspaces/edgeos/" in text:
            violations.append(
                f"tests/{name}: absolute /workspaces/edgeos/ path in tests/*.c "
                "(use EDGEC_SOURCE_DIR)"
            )
    return violations


def main():
    parser = argparse.ArgumentParser(description="edge_io DCU tombstone guard")
    parser.add_argument("--root", required=True)
    args = parser.parse_args()

    violations = check(args.root)
    violations.extend(check_test_workspace_paths(args.root))
    if violations:
        print(f"❌ [{GUARD_NAME}] {len(violations)} violation(s):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print(f"✅ [{GUARD_NAME}] no DCU tombstones in components/edge_io/src")
    return 0


if __name__ == "__main__":
    sys.exit(main())
