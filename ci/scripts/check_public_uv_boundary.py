#!/usr/bin/env python3
"""check_public_uv_boundary.py - Decision A3: <uv.h> lives only in private implementation layers.

It also enforces the same boundary for the storage/JSON/internal-ring headers
that must never be pulled into a public header: <sqlite3.h>, <cjson/cJSON.h>,
<cJSON.h> and the edge_core-private "shmring.h". Public headers may only
forward-declare those opaque types when a pointer crosses the port.

ENDSTATE v2.3 Decision A3 (2026-12-03) is the authority this guard encodes:

  * foundation/, every public header scanned here (foundation |
    components | domain | infra | sdk include trees) and pure domain code
    contain ZERO <uv.h> and ZERO zlog. Component, infra and sdk public headers
    may forward-declare uv_loop_t and pass it by pointer; foundation/include
    may not name uv at all.
  * Private implementation files under infra/*/src/ ARE the legal home for
    <uv.h>. This guard does not scan them, and no unit may ban them: that
    placement is the decision, not a leak.
  * foundation must link neither libuv nor zlog.
  * No component CMakeLists.txt may link libuv as PUBLIC; PRIVATE is the only
    legal visibility for a component's private libuv use.
  * uv_default_loop() is forbidden in foundation/, components/ and infra/ and
    in every target outside targets/*/app/: libraries and support code must
    take a loop from their caller (only targets/*/app/ composition roots may
    lazily create the process-global default loop).

Strict zero baseline: the ARCH-UV-01 debt ledger is retired. Any violation
fails, and a non-empty ci/baseline/check_public_uv_boundary.txt fails too, so
pinned debt cannot come back. With --build, every foundation static archive
must also prove through `nm -u` that it has ZERO undefined uv_* / zlog* symbol.

Violations print with a UV_BOUNDARY_VIOLATION marker.
"""

import argparse
import glob
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c_source_scan

MARKER = "UV_BOUNDARY_VIOLATION"
GUARD_NAME = "UV_BOUNDARY"
BASELINE = os.path.join("ci", "baseline", "check_public_uv_boundary.txt")
HEADER_GLOBS = (
    "foundation/include/**/*.h",
    "components/**/include/**/*.h",
    "domain/**/include/**/*.h",
    "infra/**/include/**/*.h",
    "sdk/**/*.h",
)
FOUNDATION_ARCHIVES = (
    "libedge_foundation.a",
    "libedge_log.a",
    "libedge_netbuf.a",
    "libedge_codec.a",
    "libedge_crypto.a",
    "libedge_math.a",
)
INCLUDE_UV = re.compile(r'^\s*#\s*include\s*[<"]uv\.h[>"]')
FORBIDDEN_PUBLIC_INCLUDES = (
    (re.compile(r'^\s*#\s*include\s*[<"](?:sqlite3)\.h[>"]'), "third-party header"),
    (re.compile(r'^\s*#\s*include\s*[<"](?:cjson/cJSON(?:_Utils)?|cJSON)\.h[>"]'), "third-party header"),
    (re.compile(r'^\s*#\s*include\s*[<"]shmring\.h[>"]'), "edge_core-private ring header"),
)
UV_TOKEN = re.compile(r"(?<![A-Za-z0-9_])uv_[A-Za-z0-9_]+")
UV_LOOP_FORWARD = re.compile(r"\s*typedef\s+struct\s+uv_loop_s\s+uv_loop_t\s*;\s*")
LINK_CALL = re.compile(r"(?:target_link_libraries|link_libraries)\s*\(([^)]*)\)")
LINK_TARGET = re.compile(r"\b(?:libuv|zlog)::[A-Za-z0-9_.:+-]+")
LIBUV_TARGET = re.compile(r"\blibuv::[A-Za-z0-9_.:+-]+")
NM_UNDEFINED = re.compile(r"^\s*(?:[0-9a-fA-F]+\s+)?[Uw]\s+(\S+)\s*$")
SOURCE_DEFAULT_LOOP_GLOBS = (
    "foundation/**/*.c",
    "components/**/*.c",
    "infra/**/*.c",
    "foundation/**/*.h",
    "components/**/*.h",
    "infra/**/*.h",
)
TARGET_DEFAULT_LOOP_GLOBS = (
    "targets/**/*.c",
    "targets/**/*.h",
)
ALLOWED_DEFAULT_LOOP_TARGET = re.compile(r"^targets/[^/]+/app/")
UV_DEFAULT_LOOP = re.compile(r"\buv_default_loop\s*\(")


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
        for pattern, kind in FORBIDDEN_PUBLIC_INCLUDES:
            if pattern.match(line):
                _violation(found, rel, lineno, line.strip(),
                           f"forbidden {kind} include in a public header; "
                           "forward-declare the opaque type instead")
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


def _strip_cmake_comments(text):
    # shortcut: a '#' inside a quoted CMake argument would start a comment here;
    # revisit if a link argument ever contains one.
    return "\n".join(line.split("#", 1)[0] for line in text.splitlines())


def _scan_foundation_cmake(path, rel, found):
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = _strip_cmake_comments(handle.read())
    for match in LINK_CALL.finditer(text):
        lineno = text.count("\n", 0, match.start()) + 1
        for target in LINK_TARGET.findall(match.group(1)):
            _violation(found, rel, lineno, target,
                       "foundation is a pure library and must not link libuv or zlog")


def _scan_module_cmake(path, rel, found):
    """No component/domain/infra CMakeLists.txt may link libuv as PUBLIC.

    A call with no visibility keyword is the old CMake signature, whose
    dependencies are PUBLIC by definition, so it is treated as PUBLIC until a
    PRIVATE/INTERFACE keyword starts the next section.
    """
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = _strip_cmake_comments(handle.read())
    for match in LINK_CALL.finditer(text):
        lineno = text.count("\n", 0, match.start()) + 1
        visibility = "PUBLIC"
        for token in match.group(1).split():
            if token in ("PUBLIC", "PRIVATE", "INTERFACE"):
                visibility = token
            elif LIBUV_TARGET.fullmatch(token) and visibility == "PUBLIC":
                _violation(found, rel, lineno, token,
                           "module links libuv as PUBLIC; use PRIVATE")


def _scan_default_loop(path, rel, found):
    """uv_default_loop() is only legal in targets/*/app/ composition roots."""
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = c_source_scan.strip_comments(handle.read())
    for match in UV_DEFAULT_LOOP.finditer(text):
        lineno = text.count("\n", 0, match.start()) + 1
        _violation(found, rel, lineno, "uv_default_loop",
                   "uv_default_loop() is forbidden outside targets/*/app/ composition roots; "
                   "take the loop from the caller")


def _scan_foundation_archives(build_dir, found):
    """Prove zero undefined uv_*/zlog* symbols in every foundation archive."""
    for name in FOUNDATION_ARCHIVES:
        rel = f"foundation/{name}"
        path = os.path.join(build_dir, rel)
        if not os.path.isfile(path):
            _violation(found, rel, 0, name,
                       "foundation archive missing under --build")
            continue
        try:
            result = subprocess.run(["nm", "-u", path], capture_output=True, text=True)
        except FileNotFoundError:
            _violation(found, rel, 0, "nm",
                       "nm is not available to prove the symbol boundary")
            continue
        if result.returncode != 0:
            _violation(found, rel, 0, "nm",
                       f"nm -u failed with rc {result.returncode}")
            continue
        for line in result.stdout.splitlines():
            match = NM_UNDEFINED.match(line)
            if not match:
                continue
            symbol = match.group(1)
            if symbol.startswith(("uv_", "zlog")):
                _violation(found, rel, 0, symbol,
                           "foundation archive has an undefined libuv/zlog symbol")


def scan(root, build_dir=None):
    raw = []
    headers = []
    module_cmakes = []
    for pattern in HEADER_GLOBS:
        for path in glob.glob(os.path.join(root, pattern), recursive=True):
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            headers.append(rel)
            _scan_header(path, rel, raw)
    for path in glob.glob(os.path.join(root, "foundation", "**", "CMakeLists.txt"),
                          recursive=True):
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        _scan_foundation_cmake(path, rel, raw)
    cmake_globs = (
        os.path.join(root, "components", "*", "CMakeLists.txt"),
        os.path.join(root, "infra", "**", "CMakeLists.txt"),
        os.path.join(root, "domain", "**", "CMakeLists.txt"),
    )
    for pattern in cmake_globs:
        for path in glob.glob(pattern, recursive=True):
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            module_cmakes.append(rel)
            _scan_module_cmake(path, rel, raw)
    for pattern in SOURCE_DEFAULT_LOOP_GLOBS + TARGET_DEFAULT_LOOP_GLOBS:
        for path in glob.glob(os.path.join(root, pattern), recursive=True):
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            if rel.startswith("targets/") and ALLOWED_DEFAULT_LOOP_TARGET.match(rel):
                continue
            _scan_default_loop(path, rel, raw)
    if build_dir:
        _scan_foundation_archives(build_dir, raw)
    return raw, sorted(headers), sorted(module_cmakes)


def _load_ledger(path):
    entries = []
    with open(path, encoding="utf-8") as handle:
        for raw_line in handle:
            line = raw_line.strip()
            if line and not line.startswith("#"):
                entries.append(line)
    return entries


def _print_violations(violations, header):
    print(f"❌ [{GUARD_NAME}] {header}:")
    for rel, line, token, detail in violations:
        where = f"{rel}:{line}" if line else rel
        print(f"  - {where}: {MARKER}: {detail} [{token}]")


def main():
    parser = argparse.ArgumentParser(
        description="Enforce the Decision A3 <uv.h>/zlog boundary")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--build", help="build dir for the foundation nm assertion")
    args = parser.parse_args()

    root = os.path.abspath(args.root)
    baseline_path = os.path.join(root, BASELINE)
    build_dir = os.path.abspath(args.build) if args.build else None
    raw, headers, module_cmakes = scan(root, build_dir)

    if os.path.exists(baseline_path):
        entries = _load_ledger(baseline_path)
        if entries:
            print(f"❌ [{GUARD_NAME}] strict zero-baseline: "
                  f"{len(entries)} retired ledger entr"
                  f"{'y' if len(entries) == 1 else 'ies'} still pinned:")
            for entry in entries:
                print(f"  - {entry}: {MARKER} retired ledger entry; delete the "
                      "ledger instead of pinning debt")
            return 1

    if not headers:
        print(f"❌ [{GUARD_NAME}] vacuous scan: no public headers under {root}")
        return 1

    if raw:
        _print_violations(raw, f"{len(raw)} violation(s)")
        return 1

    archives = f", {len(FOUNDATION_ARCHIVES)} foundation archives nm-clean" if build_dir else ""
    print(f"✅ [{GUARD_NAME}] clean: 0 violation(s) ({len(headers)} public headers, "
          f"{len(module_cmakes)} module CMakeLists{archives})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
