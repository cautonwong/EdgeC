#!/usr/bin/env python3
"""check_management_plane.py - single management plane guard (W1-03).

Rules enforced:
  1. No C file under infra/uds_rpc/ may create or bind a TCP socket for
     HTTP serving (uv_tcp_init / uv_tcp_bind). The C product's management
     plane is HTTP/1.1 over AF_UNIX only. The scan root must contain at
     least one .c/.h file (fail-closed against a vacuous scan).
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
    uds_rpc = os.path.join(root, "infra", "uds_rpc")
    scanned = 0
    for path in _iter_files(uds_rpc, (".c", ".h")):
        scanned += 1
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
    if scanned == 0:
        violations.append(
            "MANAGEMENT_PLANE_SCAN_EMPTY infra/uds_rpc scanned 0 .c/.h file(s); "
            "refusing a vacuous management-plane pass"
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

    return violations, scanned


def main():
    parser = argparse.ArgumentParser(description="Single management plane guard (W1-03)")
    parser.add_argument("--root", default=".", help="Repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    violations, scanned = check(root)
    if violations:
        print(f"❌ [MANAGEMENT_PLANE] {len(violations)} violation(s) "
              f"(infra/uds_rpc scanned {scanned} .c/.h file(s)):")
        for violation in violations:
            print(f"  - {violation}")
        return 1
    print(
        f"✅ [MANAGEMENT_PLANE] C UDS-only (infra/uds_rpc scanned {scanned} .c/.h "
        "file(s)), go/cmd=edge-webd, zero Go SHM references"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
