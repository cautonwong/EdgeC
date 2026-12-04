#!/usr/bin/env python3
"""
check_protocol_id_isolation.py - Protocol ID Isolation Guard

Enforces that protocol point/object IDs (DL/T 698 OI/OAD/OMD, Modbus register
addresses, IEC-104 IOA, DL/T 645 DI constants) only appear under `cmd/`, while
`foundation/`, `domain/`, `components/` and `infra/` remain protocol-ID agnostic.
"""

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c_source_scan

SCAN_ROOTS = ("foundation", "domain", "components", "infra", "modules", "adapters")
SOURCE_EXTS = (".c", ".h")

GENERIC_FRAMING_ALLOWLIST = {
    "DLT645_DI_LEN",
    "DLT698_OAD_LEN",
    "DLT698_OMD_LEN",
    "DLT698_OI_LEN",
    "DLT698_ROAD_MAX",
}

PROTO_IDENT_RE = re.compile(
    r"\b("
    r"DLT698_OI(?:_[A-Z0-9_]+)?|"
    r"DLT698_OAD(?:_[A-Z0-9_]+)?|"
    r"DLT698_OMD(?:_[A-Z0-9_]+)?|"
    r"OI_[A-Z0-9_]+|"
    r"OAD_[A-Z0-9_]+|"
    r"OMD_[A-Z0-9_]+|"
    r"MODBUS_REG_[A-Z0-9_]+|"
    r"IEC104_IOA_[A-Z0-9_]+|"
    r"DLT645_DI_[A-Z0-9_]+"
    r")\b"
)

DEFINE_RE = re.compile(r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\b")
ENUM_ASSIGN_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=")


def scan_file(path, relpath):
    violations = []
    with open(path, encoding="utf-8", errors="replace") as handle:
        cleaned = c_source_scan.strip_comments(handle.read())
    for lineno, line in enumerate(cleaned.splitlines(), 1):
        ident = None
        m = DEFINE_RE.match(line)
        if m:
            ident = m.group(1)
        else:
            m2 = ENUM_ASSIGN_RE.match(line)
            if m2:
                ident = m2.group(1)
        if not ident or ident in GENERIC_FRAMING_ALLOWLIST:
            continue
        if PROTO_IDENT_RE.fullmatch(ident):
            violations.append(
                f"PROTOCOL_ID_OUTSIDE_CMD: {relpath}:{lineno}: `{ident}` must live under targets/"
            )
    return violations


def check_repo(root):
    root = os.path.abspath(root)
    violations = []
    for sub in SCAN_ROOTS:
        scan_dir = os.path.join(root, sub)
        if not os.path.isdir(scan_dir):
            continue
        for cur_root, dirs, files in os.walk(scan_dir):
            dirs[:] = sorted(
                d for d in dirs if d not in c_source_scan.SHARED_PRUNE_DIRS
            )
            if c_source_scan.skip_subtree(cur_root, root):
                dirs[:] = []
                continue
            for fname in sorted(files):
                if not fname.endswith(SOURCE_EXTS):
                    continue
                full = os.path.join(cur_root, fname)
                rel = os.path.relpath(full, root).replace("\\", "/")
                violations.extend(scan_file(full, rel))
    return violations


def main():
    parser = argparse.ArgumentParser(
        description="Verify protocol IDs do not leak outside cmd/"
    )
    parser.add_argument("--root", default=".", help="Repository root to scan")
    args = parser.parse_args()

    violations = check_repo(args.root)
    if violations:
        for v in violations:
            print(v, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
