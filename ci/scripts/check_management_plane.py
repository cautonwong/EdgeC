#!/usr/bin/env python3
"""check_management_plane.py - single management plane guard (W1-03).

Rules enforced:
  1. No C file under adapters/rest_api/ may create or bind a TCP socket for
     HTTP serving (uv_tcp_init / uv_tcp_bind). The C product's management
     plane is HTTP/1.1 over AF_UNIX only.
  2. go/cmd/ contains exactly one command: edge-webd.
  3. No Go file references edgeos.go/pkg/shm or /dev/shm (zero Go SHM).
"""

import argparse
import os
import re
import sys

# A macro definition (`#define LEGACY uv_tcp_init`) is itself a violation,
# so match the token without requiring a call parenthesis.
TCP_CALL = re.compile(r"\buv_tcp_(?:bind|init)\b")
GO_SHM_IMPORT = re.compile(r'"edgeos\.go/pkg/shm(?:/|")')
# Runtime-built paths (`filepath.Join("/dev", "shm")`) carry both tokens on
# one line; a literal "/dev/shm" also matches.
DEV_SHM = re.compile(r"(?:/dev[^\n]*\bshm\b|\bshm\b[^\n]*/dev)")
PACKAGE_MAIN = re.compile(r"^\s*package\s+main\b", re.MULTILINE)

PRUNE = {".git", "node_modules", "build", ".venv", "dist"}


def _iter_files(root, suffixes):
    for base, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in PRUNE]
        for name in files:
            if name.endswith(suffixes):
                yield os.path.join(base, name)


def check(root):
    violations = []
    rest_api = os.path.join(root, "adapters", "rest_api")
    if os.path.isdir(rest_api):
        for path in _iter_files(rest_api, (".c", ".h")):
            try:
                text = open(path, encoding="utf-8", errors="ignore").read()
            except OSError:
                continue
            for line_no, line in enumerate(text.splitlines(), 1):
                if TCP_CALL.search(line):
                    rel = os.path.relpath(path, root).replace("\\", "/")
                    violations.append(
                        f"MANAGEMENT_PLANE_TCP_LISTENER {rel}:{line_no}: "
                        f"{line.strip()}"
                    )

    go_cmd = os.path.join(root, "go", "cmd")
    if os.path.isdir(go_cmd):
        commands = set()
        for path in _iter_files(go_cmd, (".go",)):
            try:
                text = open(path, encoding="utf-8", errors="ignore").read()
            except OSError:
                continue
            if PACKAGE_MAIN.search(text):
                rel_dir = os.path.dirname(os.path.relpath(path, root)).replace("\\", "/")
                commands.add(rel_dir)
        expected = {"go/cmd/edge-webd"}
        if commands != expected:
            violations.append(
                "GO_CMD_NOT_CONSOLIDATED go/cmd main packages must be exactly "
                "go/cmd/edge-webd, found: " + ", ".join(sorted(commands))
            )

    go_root = os.path.join(root, "go")
    if os.path.isdir(go_root):
        for path in _iter_files(go_root, (".go",)):
            try:
                text = open(path, encoding="utf-8", errors="ignore").read()
            except OSError:
                continue
            rel = os.path.relpath(path, root).replace("\\", "/")
            for line_no, line in enumerate(text.splitlines(), 1):
                if GO_SHM_IMPORT.search(line):
                    violations.append(f"GO_SHM_REFERENCE {rel}:{line_no}: {line.strip()}")
                elif DEV_SHM.search(line):
                    violations.append(f"GO_SHM_REFERENCE {rel}:{line_no}: {line.strip()}")

    return violations


def main():
    parser = argparse.ArgumentParser(description="Single management plane guard (W1-03)")
    parser.add_argument("--root", default=".", help="Repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    violations = check(root)
    if violations:
        print(f"❌ [MANAGEMENT_PLANE] {len(violations)} violation(s):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print("✅ [MANAGEMENT_PLANE] C UDS-only, go/cmd=edge-webd, zero Go SHM references")
    return 0


if __name__ == "__main__":
    sys.exit(main())
