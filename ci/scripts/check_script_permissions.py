#!/usr/bin/env python3
"""Fail when a workflow invokes a repo script that is not executable.

A patch or archive round-trip can drop the executable bit, and CI then dies
with "Permission denied" before any test runs. Workflows are the contract:
every path they call as ./<path> must carry the executable bit.

The git index mode is the source of truth inside a worktree. WSL NTFS mounts
report every file as executable to os.access(), which made this guard blind
there; `git ls-files --stage` still records 100644 vs 100755.
"""

import argparse
import os
import re
import subprocess
import sys

INVOCATION = re.compile(r"\./([A-Za-z0-9_./-]+\.(?:sh|py))")


def git_mode(root, rel):
    """Return the staged mode ('100755') for a tracked path, or None."""
    try:
        proc = subprocess.run(
            ["git", "-C", root, "ls-files", "--stage", "--", rel],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
        )
    except OSError:
        return None
    if proc.returncode != 0 or not proc.stdout.strip():
        return None
    fields = proc.stdout.split(None, 1)
    return fields[0] if fields else None


def is_executable(root, rel):
    mode = git_mode(root, rel)
    if mode is not None:
        return mode == "100755"
    try:
        return bool(os.stat(os.path.join(root, rel)).st_mode & 0o111)
    except OSError:
        return False


def scan(root):
    workflows = os.path.join(root, ".github", "workflows")
    if not os.path.isdir(workflows):
        return []
    violations = []
    for name in sorted(os.listdir(workflows)):
        if not name.endswith((".yml", ".yaml")):
            continue
        path = os.path.join(workflows, name)
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            for line_no, line in enumerate(handle, 1):
                for match in INVOCATION.finditer(line):
                    rel = match.group(1)
                    target = os.path.join(root, rel)
                    if not os.path.isfile(target):
                        violations.append(f"{path}:{line_no}: missing {rel}")
                    elif not is_executable(root, rel):
                        violations.append(f"{path}:{line_no}: not executable {rel}")
    return violations


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    violations = scan(os.path.abspath(args.root))
    if violations:
        print("[SCRIPT_PERMISSIONS] workflow invokes non-executable or missing scripts:")
        for item in violations:
            print("  " + item)
        return 1
    print("[SCRIPT_PERMISSIONS] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
