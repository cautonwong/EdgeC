#!/usr/bin/env python3
"""check_global_state_placement.py - writable globals/statics belong in cmd/.

The composition root (cmd/) allocates long-lived resources and injects them.
A writable global, static variable or thread-local in modules/, foundation/
or adapters/ is hidden state that no composition root controls. This guard
reads the compiled object files, so macros and generated code cannot hide a
definition, and it classifies by section flags: only sections that stay
read-only after relocation pass.

Data shape: one compile_commands entry gives (source, object). Per object,
readelf section headers give (name, flags), and readelf symbols give
(type, binding, size, section index, name). A violation is
(source path relative to the root, symbol), which is also the allowlist key.

--selftest replays real readelf lines and in-memory tuples; it needs no
build and writes no files. Live mode needs --build with
compile_commands.json.
"""

import argparse
import json
import os
import re
import shlex
import subprocess
import sys

SKIP_SOURCE_PREFIXES = ("targets/", "tests/", "third-party/", ".local/", "build/")
COMPILER_SYMBOL_PREFIXES = ("__gcov", "__asan", "__tsan", "__ubsan",
                            "__llvm", "__gnu_lto", "__sanitizer")
LTO_SECTION_PREFIXES = (".gnu.lto", ".llvmbc", ".llvm.lto")
LTO_SYMBOL = "__gnu_lto_slim"
MIN_OBJECTS = 100
ALLOWLIST = os.path.join("ci", "baseline", "global_state_allowlist.tsv")
DEFAULT_REASON = ("pre-existing writable global; inject it from the "
                  "composition root, then remove this entry")
PREFIX = "[GLOBAL_STATE]"
SECTION_LINE_RE = re.compile(
    r"^\s*\[\s*(\d+)\]\s+(.*?)\s+(\S+)\s+[0-9a-fA-F]+\s+"
    r"[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+[0-9a-fA-F]+\s+(\S*)\s+"
    r"\d+\s+\d+\s+\d+\s*$")


def _writable_section(name, flags):
    if "W" not in flags:
        return False
    # Only the linker-recognised RELRO prefix is read-only after relocation.
    # A section merely named .rodata.evil keeps SHF_WRITE and must be flagged.
    return not (name == ".data.rel.ro" or name.startswith(".data.rel.ro."))


def _violations(sections, symbols):
    """(symbol, section, size) for writable symbols in this object."""
    found = []
    for ndx, bind, name, size in symbols:
        if size <= 0 or name.startswith(COMPILER_SYMBOL_PREFIXES):
            continue
        if bind not in ("LOCAL", "GLOBAL", "WEAK", "UNIQUE"):
            continue
        if ndx == "COM":
            found.append((name, "COMMON", size))
            continue
        try:
            section = sections[int(ndx)]
        except (ValueError, KeyError):
            continue
        if _writable_section(*section):
            found.append((name, section[0], size))
    return found


def _sections(text):
    sections = {}
    for line in text.splitlines():
        match = SECTION_LINE_RE.match(line)
        if not match:
            continue
        sections[int(match.group(1))] = (match.group(2).strip(), match.group(4))
    return sections


def _symbols(text):
    symbols = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) < 8 or parts[3] not in ("OBJECT", "TLS"):
            continue
        try:
            # readelf prints symbol sizes >= 0x10000 in hexadecimal.
            size = int(parts[2], 0)
        except ValueError:
            continue
        symbols.append((parts[6], parts[4], parts[7], size))
    return symbols


def _relative(path, base):
    rel = os.path.relpath(path, base)
    if rel.startswith("..") or os.path.isabs(rel):
        return None
    return rel


def _checked_source(rel):
    if rel is None:
        return False
    return not any(rel.startswith(prefix) for prefix in SKIP_SOURCE_PREFIXES)


def _readelf(args, path):
    result = subprocess.run(args + [path], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or f"readelf failed: {path}")
    return result.stdout


def _resolve_object_path(entry, build, exists=os.path.isfile):
    """Resolve a compile_commands object path for Ninja and Unix Makefiles.

    Ninja stores an absolute output path or one relative to the build root
    (`directory` is the build root). CMake's Unix Makefiles generator sets
    `directory` to `<build>/<subdir>` and writes `output` relative to `<build>`
    while `-o` in `command` is relative to `<subdir>`. Trying both bases avoids
    duplicating `<subdir>/<subdir>`.
    """
    directory = os.path.abspath(entry.get("directory") or build)
    build_abs = os.path.abspath(build)
    obj = entry.get("output")
    if not obj:
        parts = shlex.split(entry.get("command", ""))
        for i, part in enumerate(parts):
            if part == "-o" and i + 1 < len(parts):
                obj = parts[i + 1]
                break
            if part.startswith("-o") and len(part) > 2:
                obj = part[2:]
                break
    if not obj:
        return None
    if os.path.isabs(obj):
        return os.path.normpath(obj)
    candidates = [
        os.path.normpath(os.path.join(directory, obj)),
        os.path.normpath(os.path.join(build_abs, obj)),
    ]
    if candidates[1] == candidates[0]:
        candidates = candidates[:1]
    for candidate in candidates:
        if exists(candidate):
            return candidate
    rel_dir = os.path.relpath(directory, build_abs)
    if len(candidates) > 1 and rel_dir not in (".", os.curdir) \
            and not rel_dir.startswith("..") \
            and (obj == rel_dir or obj.startswith(rel_dir + os.sep)):
        return candidates[1]
    return candidates[0]


def _collect(root, build, problems):
    compile_commands = os.path.join(build, "compile_commands.json")
    if not os.path.isfile(compile_commands):
        problems.append(f"missing {compile_commands}")
        return {}, 0, 0, 0
    with open(compile_commands, encoding="utf-8") as handle:
        entries = json.load(handle)
    root_abs = os.path.abspath(root)
    root_real = os.path.realpath(root_abs)
    found = {}
    objects = set()
    lto_reported = set()
    skipped = 0
    symbol_count = 0
    for entry in entries:
        source = os.path.abspath(entry.get("file", ""))
        declared = _relative(source, root_abs)
        real = _relative(os.path.realpath(source), root_real)
        if not (_checked_source(declared) or _checked_source(real)):
            skipped += 1
            continue
        rel = declared if _checked_source(declared) else real
        obj = _resolve_object_path(entry, build)
        if not obj or not os.path.isfile(obj):
            problems.append(f"missing object for `{rel}`: {obj}")
            continue
        try:
            sections = _sections(_readelf(["readelf", "-SW"], obj))
            symbols = _symbols(_readelf(["readelf", "-sW"], obj))
        except (OSError, RuntimeError) as exc:
            problems.append(f"cannot read `{rel}`: {exc}")
            continue
        if any(name.startswith(LTO_SECTION_PREFIXES) for name, _flags in sections.values()) \
                or any(name == LTO_SYMBOL for _ndx, _bind, name, _size in symbols):
            if rel not in lto_reported:
                problems.append(f"`{rel}` is an LTO object; run the guard on a non-LTO build")
                lto_reported.add(rel)
            continue
        objects.add(os.path.realpath(obj))
        symbol_count += len(symbols)
        for name, section, size in _violations(sections, symbols):
            found.setdefault((rel, name), (section, size))
    return found, len(objects), symbol_count, skipped


def _load_allowlist(path):
    entries = {}
    problems = []
    if not os.path.isfile(path):
        return entries, problems
    with open(path, encoding="utf-8") as handle:
        for lineno, raw in enumerate(handle, 1):
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            fields = line.split("\t")
            if len(fields) != 3 or not fields[2].strip():
                problems.append(f"{path}:{lineno}: expected source, symbol and a reason")
                continue
            key = (os.path.normpath(fields[0]), fields[1])
            if key in entries:
                problems.append(f"{path}:{lineno}: duplicate entry {fields[0]} {fields[1]}")
                continue
            entries[key] = fields[2].strip()
    return entries, problems


def _write_allowlist(path, found, existing):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        for key in sorted(found):
            reason = existing.get(key, DEFAULT_REASON)
            handle.write(f"{key[0]}\t{key[1]}\t{reason}\n")


def _vacuity(checked, symbol_count):
    return checked < MIN_OBJECTS or symbol_count == 0


def _selftest():
    section_text = "\n".join([
        "  [ 0]                   NULL            0000000000000000 000000 000000 00      0   0  0",
        "  [ 3] .data             PROGBITS        0000000000000000 000054 000004 00  WA  0   0  4",
        "  [ 5] .rodata evil      PROGBITS        0000000000000000 000058 000004 00  WA  0   0  1",
        "  [ 6] .tbss             NOBITS          0000000000000000 00005c 000004 00 WAT  0   0  4",
        "  [ 7] .data.rel.ro.local PROGBITS        0000000000000000 000620 000070 00  WA  0   0 32",
        "  [12] .symtab           SYMTAB          0000000000000000 0000e0 0000c0 18     13   3  8",
    ])
    symbol_text = "\n".join([
        "     3: 0000000000000000     4 OBJECT  GLOBAL DEFAULT    5 g_space_state",
        "     5: 0000000000000000     4 OBJECT  GLOBAL DEFAULT    3 __g_state",
        "     7: 0000000000000000     4 TLS     GLOBAL DEFAULT    6 tls_state",
        "     9: 0000000000000000     8 OBJECT  GLOBAL DEFAULT    5 __gcov0.foo",
        "    11: 0000000000000000    16 OBJECT  LOCAL  DEFAULT    7 k_ops",
        "    13: 0000000000000000 0x138000 OBJECT  LOCAL  DEFAULT    3 big_arena",
    ])
    sections = _sections(section_text)
    symbols = _symbols(symbol_text)
    got = {name for name, _section, _size in _violations(sections, symbols)}
    expected = {"g_space_state", "__g_state", "tls_state", "big_arena"}
    failures = 0

    def check(label, ok):
        nonlocal failures
        if ok:
            print(f"  ✅ [SELFTEST_PASS] {label}")
        else:
            print(f"❌ [SELFTEST_FAIL] {label}")
            failures += 1

    check("parser: space in section name, empty flag column and TLS symbols",
          sections.get(5) == (".rodata evil", "WA")
          and sections.get(12, ("",))[0] == ".symtab"
          and ("tls_state" in {symbol[2] for symbol in symbols}))
    check("writable .rodata-like, TLS and __-prefixed globals are flagged; "
          "RELRO and gcov pass", got == expected)
    check("hexadecimal readelf sizes (>= 100 KB) are parsed, never skipped",
          any(name == "big_arena" and size == 0x138000
              for name, _section, size in _violations(sections, symbols)))
    check("cmd/, tests/ and third-party/ sources are not checked",
          not _checked_source("targets/dcu/app/main.c")
          and not _checked_source("tests/test_x.c")
          and not _checked_source("third-party/ua_types.c")
          and _checked_source("components/edge_core/src/datahub.c"))
    check("vacuity: no objects or no symbols fails, a full scan passes",
          _vacuity(0, 0) and _vacuity(10, 100)
          and not _vacuity(MIN_OBJECTS, 100))

    ninja_dir = "/tmp/guard-build-ninja"
    ninja_obj = ninja_dir + "/sub/CMakeFiles/sub.dir/sub.c.o"
    ninja_entry = {
        "directory": ninja_dir,
        "command": "cc -o sub/CMakeFiles/sub.dir/sub.c.o -c /src/sub/sub.c",
        "file": "/src/sub/sub.c",
        "output": ninja_obj,
    }
    check("Ninja compile_commands output resolves against the build root",
          _resolve_object_path(ninja_entry, ninja_dir, lambda path: path == ninja_obj)
          == ninja_obj)
    make_dir = "/tmp/guard-build-make"
    make_sub = make_dir + "/sub"
    make_obj = make_sub + "/CMakeFiles/sub.dir/sub.c.o"
    makefiles_output_entry = {
        "directory": make_sub,
        "command": "cc -o CMakeFiles/sub.dir/sub.c.o -c /src/sub/sub.c",
        "file": "/src/sub/sub.c",
        "output": "sub/CMakeFiles/sub.dir/sub.c.o",
    }
    makefiles_dash_o_entry = {
        "directory": make_sub,
        "command": "cc -o CMakeFiles/sub.dir/sub.c.o -c /src/sub/sub.c",
        "file": "/src/sub/sub.c",
    }
    makefiles_dash_o_build_rel = dict(
        makefiles_dash_o_entry,
        command="cc -o sub/CMakeFiles/sub.dir/sub.c.o -c /src/sub/sub.c")
    check("Unix Makefiles output resolves relative to build root, not <subdir>/<subdir>",
          _resolve_object_path(makefiles_output_entry, make_dir,
                               lambda path: path == make_obj) == make_obj)
    check("Unix Makefiles -o resolves relative to directory or build root",
          _resolve_object_path(makefiles_dash_o_entry, make_dir,
                               lambda path: path == make_obj) == make_obj
          and _resolve_object_path(makefiles_dash_o_build_rel, make_dir,
                                   lambda path: path == make_obj) == make_obj)
    check("missing Makefiles object path is reported without <subdir>/<subdir>",
          _resolve_object_path(makefiles_output_entry, make_dir, lambda path: False) == make_obj
          and _resolve_object_path(makefiles_dash_o_entry, make_dir,
                                   lambda path: False) == make_obj)
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(
        description="Writable globals/statics must live in cmd/ (composition root)")
    parser.add_argument("--root", default=".", help="Repository root")
    parser.add_argument("--build", help="Build directory with compile_commands.json")
    parser.add_argument("--allowlist", help=f"Default: <root>/{ALLOWLIST}")
    parser.add_argument("--update-allowlist", action="store_true")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()

    if args.selftest:
        return _selftest()
    if not args.build:
        parser.error("--build is required unless --selftest is given")

    root = os.path.abspath(args.root)
    allowlist_path = args.allowlist or os.path.join(root, ALLOWLIST)
    problems = []
    existing, allowlist_problems = _load_allowlist(allowlist_path)
    problems.extend(allowlist_problems)
    found, checked, symbol_count, skipped = _collect(
        root, os.path.abspath(args.build), problems)

    if _vacuity(checked, symbol_count):
        problems.append(
            f"vacuous scan: {checked} object(s), {symbol_count} symbol(s); "
            "need a complete non-LTO build with compile_commands.json")
    if problems:
        print(f"❌ {PREFIX} {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1

    if args.update_allowlist:
        _write_allowlist(allowlist_path, found, existing)
        print(f"✅ {PREFIX} allowlist updated: {len(found)} entrie(s), "
              f"{skipped} source(s) outside the checked trees")
        return 0

    unlisted = {key: value for key, value in found.items() if key not in existing}
    for (source, symbol), (section, size) in sorted(unlisted.items()):
        problems.append(
            f"{source}: `{symbol}` is a writable {section} object ({size} bytes) "
            "outside cmd/; move the state into the composition root or register "
            "an exception with a reason")
    for key in sorted(set(existing) - set(found)):
        source, symbol = key
        problems.append(
            f"{allowlist_path}: stale entry for `{source}` `{symbol}` "
            "(the violation no longer exists)")
    if problems:
        print(f"❌ {PREFIX} {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"✅ {PREFIX} {checked} object(s) scanned, {symbol_count} symbol(s); "
          f"{len(found)} known writable global(s) are registered, none new; "
          f"{skipped} source(s) outside the checked trees.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
