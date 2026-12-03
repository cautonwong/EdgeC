#!/usr/bin/env python3
"""check_public_uv_boundary.py - libuv names stay out of public headers (ARCH-UV-01).

ENDSTATE §4.3: foundation/include must contain no uv names at all; module,
adapter and sdk public headers may only forward-declare uv_loop_t and pass it by
pointer; <uv.h> belongs in private implementation code, which this guard does not
scan. foundation must also not link libuv or zlog.

Violations print with a UV_BOUNDARY_VIOLATION marker. Existing debt is pinned in
ci/baseline/check_public_uv_boundary.txt as <path>|<token>|<occurrence>. Line
numbers stay out of the ledger; new entries and entries whose violation is gone
both fail, so the ledger only shrinks.
"""

import argparse
import glob
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c_source_scan

MARKER = "UV_BOUNDARY_VIOLATION"
GUARD_NAME = "UV_BOUNDARY"
BASELINE = os.path.join("ci", "baseline", "check_public_uv_boundary.txt")
HEADER_GLOBS = (
    "foundation/include/**/*.h",
    "modules/*/include/**/*.h",
    "adapters/*/include/**/*.h",
    "sdk/**/*.h",
)
INCLUDE_UV = re.compile(r'^\s*#\s*include\s*[<"]uv\.h[>"]')
UV_TOKEN = re.compile(r"(?<![A-Za-z0-9_])uv_[A-Za-z0-9_]+")
UV_LOOP_FORWARD = re.compile(r"\s*typedef\s+struct\s+uv_loop_s\s+uv_loop_t\s*;\s*")
LINK_CALL = re.compile(r"(?:target_link_libraries|link_libraries)\s*\(([^)]*)\)")
LINK_TARGET = re.compile(r"\b(?:libuv|zlog)::[A-Za-z0-9_.:+-]+")


def _violation(found, rel, line, token, detail):
    found.append((rel, line, token, detail))


def _scan_header(path, rel, found):
    foundation = rel.startswith("foundation/include/")
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = c_source_scan.strip_comments(handle.read())
    forward_lines = set()
    for lineno, line in enumerate(text.splitlines(), 1):
        if INCLUDE_UV.match(line):
            _violation(found, rel, lineno, "uv.h",
                       "forbidden <uv.h> include in a public header")
        if UV_LOOP_FORWARD.fullmatch(line):
            forward_lines.add(lineno)
    for match in UV_TOKEN.finditer(text):
        token = match.group(0)
        lineno = text.count("\n", 0, match.start()) + 1
        if foundation:
            _violation(found, rel, lineno, token,
                       "foundation/include must contain no uv types")
            continue
        if lineno in forward_lines and token in ("uv_loop_s", "uv_loop_t"):
            continue
        if token == "uv_loop_t":
            rest = text[match.end():].lstrip()
            if rest.startswith("*") or re.match(r"const\s*\*", rest):
                continue
            detail = "embedded uv_loop_t value; only pointer/by-pointer use is allowed"
        elif token == "uv_loop_s":
            detail = ("only the exact `typedef struct uv_loop_s uv_loop_t;` "
                      "forward declaration may name uv_loop_s")
        else:
            detail = "only the uv_loop_t forward declaration and pointer use are allowed"
        _violation(found, rel, lineno, token, detail)


def _scan_foundation_cmake(path, rel, found):
    with open(path, encoding="utf-8", errors="replace") as handle:
        # shortcut: a '#' inside a quoted CMake argument would start a comment here;
        # revisit if a link argument ever contains one.
        text = "\n".join(line.split("#", 1)[0] for line in handle.read().splitlines())
    for match in LINK_CALL.finditer(text):
        lineno = text.count("\n", 0, match.start()) + 1
        for target in LINK_TARGET.findall(match.group(1)):
            _violation(found, rel, lineno, target,
                       "foundation is a pure library and must not link libuv or zlog")


def scan(root):
    raw = []
    headers = []
    for pattern in HEADER_GLOBS:
        for path in glob.glob(os.path.join(root, pattern), recursive=True):
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            headers.append(rel)
            _scan_header(path, rel, raw)
    for path in glob.glob(os.path.join(root, "foundation", "**", "CMakeLists.txt"),
                          recursive=True):
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        _scan_foundation_cmake(path, rel, raw)
    return raw, sorted(headers)


def _fingerprinted(raw):
    counts = {}
    out = []
    for rel, line, token, detail in raw:
        key = (rel, token)
        counts[key] = counts.get(key, 0) + 1
        out.append({
            "fingerprint": f"{rel}|{token}|{counts[key]}",
            "location": f"{rel}:{line}",
            "token": token,
            "detail": detail,
        })
    return out


def _load_ledger(path):
    if not os.path.exists(path):
        return None
    entries = set()
    with open(path, encoding="utf-8") as handle:
        for raw in handle:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            parts = line.split("|")
            if len(parts) >= 3:
                entries.add("|".join(parts[:3]))
    return entries


def _write_ledger(path, violations):
    directory = os.path.dirname(path)
    if directory:
        os.makedirs(directory, exist_ok=True)
    lines = [
        "# Shrink-only ledger for check_public_uv_boundary.py (ARCH-UV-01, ENDSTATE §4.3).",
        "# Format: <path>|<token>|<occurrence>. Line numbers stay out so unrelated edits do not churn this file.",
        "# This file may only shrink: fix the code and regenerate with --update-baseline in the same change.",
        "# A stale entry (violation gone) fails the guard, so fixed debt cannot stay pinned.",
    ]
    for key in sorted({v["fingerprint"] for v in violations}):
        lines.append(key)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("\n".join(lines) + "\n")


def _print_violations(violations, header):
    print(f"❌ [{GUARD_NAME}] {header}:")
    for violation in violations:
        print(f"  - {violation['location']}: {MARKER}: "
              f"{violation['detail']} [{violation['token']}]")


def main():
    parser = argparse.ArgumentParser(
        description="Enforce the public <uv.h> boundary (ARCH-UV-01)")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--baseline", help=f"default: <root>/{BASELINE}")
    parser.add_argument("--update-baseline", action="store_true",
                        help="rewrite the ledger from the current violations")
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    baseline_path = args.baseline or os.path.join(root, BASELINE)
    raw, headers = scan(root)
    if not headers:
        print(f"❌ [{GUARD_NAME}] vacuous scan: no public headers under {root}")
        return 1
    violations = _fingerprinted(raw)

    if args.update_baseline:
        _write_ledger(baseline_path, violations)
        print(f"📝 [{GUARD_NAME}] ledger written: {baseline_path} "
              f"({len(violations)} entries, {len(headers)} public headers)")
        return 0

    ledger = _load_ledger(baseline_path)
    if ledger is None:
        if not violations:
            print(f"✅ [{GUARD_NAME}] clean: 0 violation(s) "
                  f"({len(headers)} public headers, no baseline file)")
            return 0
        _print_violations(violations, "no baseline file - strict mode")
        return 1

    found = {v["fingerprint"] for v in violations}
    new = [v for v in violations if v["fingerprint"] not in ledger]
    stale = sorted(ledger - found)
    if new or stale:
        if new:
            _print_violations(new, f"{len(new)} new violation(s) vs ledger")
        if stale:
            print(f"❌ [{GUARD_NAME}] {len(stale)} stale baseline "
                  f"entr{'y' if len(stale) == 1 else 'ies'} no longer reproduce; "
                  "regenerate the ledger with --update-baseline:")
            for key in stale:
                print(f"  - {key}: {MARKER} stale baseline entry")
        return 1

    print(f"✅ [{GUARD_NAME}] clean: {len(violations)} violation(s) match the "
          f"baseline; 0 new, 0 stale ({len(headers)} public headers)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
