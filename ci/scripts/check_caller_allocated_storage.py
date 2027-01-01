#!/usr/bin/env python3
"""
check_caller_allocated_storage.py - Caller-Allocated Storage & Opaque Pointer Guard (AEP-752 / Issue #340)

Enforces:
1. Physical Opaque Encapsulation: Aggregate roots / domain entities expose opaque pointers and aligned storage placeholders (*_storage_t);
2. Placement Construction: Entities provide *_create_in(store, ...) placement constructors without internal dynamic allocations;
3. Compile-Time Assertions: Source files (.c) implementing *_storage_t must contain _Static_assert(sizeof(...) <= sizeof(..._storage_t));
4. Zero Dynamic Memory: No malloc/calloc calls inside placement constructor functions.
"""

import sys
import os
import re
import argparse

# Matches aligned storage buffer: typedef struct { alignas(...) uint8_t raw[N]; } foo_storage_t;
OPAQUE_STORAGE_TYPEDEF_PAT = re.compile(
    r'typedef\s+struct\s*\{[^}]*(?:alignas|_Alignas)\s*\([^)]+\)[^}]*(?:uint8_t|char)\s+\w+\[\d+\];?[^}]*\}\s*(\w+_storage_t)\s*;',
    re.DOTALL
)

# Matches unaligned storage buffer: typedef struct { uint8_t raw[N]; } foo_storage_t; (lacks alignas)
NON_ALIGNED_STORAGE_PAT = re.compile(
    r'typedef\s+struct\s*\{(?![^}]*(?:alignas|_Alignas))[^}]*(?:uint8_t|char)\s+\w+\[\d+\];?[^}]*\}\s*(\w+_storage_t)\s*;',
    re.DOTALL
)

CREATE_IN_PAT = re.compile(r'^\s*(\w+)\s*\*\s*(\w+_create_in)\s*\(\s*(\w+_storage_t)\s*\*\s*(\w+)')

# Whole-signature + opening brace, so the body can be brace-matched as a unit.
CREATE_IN_BODY_PAT = re.compile(
    r'\w+\s*\*\s*(\w+_create_in)\s*\([^;{)]*\w+_storage_t\s*\*\s*\w*[^;{)]*\)\s*\{'
)

ALLOC_CALL_PAT = re.compile(r'\b(?:malloc|calloc|realloc|valloc|aligned_alloc|strdup|strndup)\s*\(')
STATIC_ASSERT_STORAGE_PAT = re.compile(r'_Static_assert\s*\(\s*sizeof\s*\(\s*struct\s+\w+\s*\)\s*<=\s*sizeof\s*\(\s*(\w+_storage_t)\s*\)')

from c_source_scan import SHARED_PRUNE_DIRS, skip_subtree, strip_comments

PRUNE_DIRS = {".git", ".local", ".venv", ".vscode", ".code-review-graph", "build", "third-party", "node_modules", "docs", "web", "docker"} | SHARED_PRUNE_DIRS

# #412 shrink-only ratchet: header-declared `X_create(` names must each have a
# caller-allocated `X_create_in(` counterpart, tracked in a baseline ledger that
# may only shrink.
BASELINE_REL = os.path.join("ci", "baseline", "user_alloc_missing_create_in.txt")
CREATE_DECL_PAT = re.compile(r'\b(\w+_create)\s*\(')
CREATE_IN_DECL_PAT = re.compile(r'\b(\w+_create_in)\s*\(')
# External API calls that the header scan legitimately sees (edge_os_port.h
# inline wrapper) but that are not project-owned factories.
EXTERNAL_API_EXEMPT = {"pthread_create"}


def _iter_files(target_dir, suffixes):
    for root, dirs, files in os.walk(target_dir):
        dirs[:] = [d for d in dirs if not d.startswith(".") and d not in PRUNE_DIRS]
        if skip_subtree(root, target_dir):
            continue
        for f in files:
            if f.endswith(suffixes):
                yield os.path.join(root, f)


def collect_create_entries(target_dir):
    """Return ({create_name: [(rel_path, line)]}, {create_in_name}) from headers."""
    declares = {}
    in_names = set()
    for h_file in _iter_files(target_dir, ('.h', '.hpp')):
        rel_path = os.path.relpath(h_file, target_dir).replace('\\', '/')
        try:
            with open(h_file, 'r', encoding='utf-8', errors='ignore') as f:
                content = strip_comments(f.read())
        except Exception:
            continue
        for m in CREATE_DECL_PAT.finditer(content):
            name = m.group(1)
            if name.endswith('_create_in') or name.endswith('_v2'):
                continue
            line_no = content.count('\n', 0, m.start()) + 1
            declares.setdefault(name, []).append((rel_path, line_no))
        for m in CREATE_IN_DECL_PAT.finditer(content):
            in_names.add(m.group(1))
    return declares, in_names


def load_ratchet_baseline(path):
    names = set()
    if not os.path.isfile(path):
        return names
    with open(path, 'r', encoding='utf-8') as f:
        for raw_line in f:
            name = raw_line.split('#', 1)[0].strip()
            if name:
                names.add(name)
    return names


def write_ratchet_baseline(path, names):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    lines = [
        "# Shrink-only ledger for issue #412: header-declared `X_create(` names",
        "# that do not yet have a caller-allocated `X_create_in(...)` counterpart.",
        "# One name per line, sorted. The list may only shrink:",
        "#   - a new X_create without X_create_in is a violation, not a new entry;",
        "#   - an entry that gains create_in (or disappears) must be removed.",
        "# Regenerate after a batch with --update-baseline; never hand-edit.",
    ]
    externals = sorted(n for n in names if n in EXTERNAL_API_EXEMPT)
    if externals:
        lines.append("# External API exemption (not a project-owned factory; no create_in planned):")
        for name in externals:
            lines.append(f"#   {name}")
    lines.extend(sorted(names))
    with open(path, 'w', encoding='utf-8') as f:
        f.write("\n".join(lines) + "\n")


def check_create_in_ratchet(target_dir):
    violations = []
    declares, in_names = collect_create_entries(target_dir)
    actual_gap = {n for n in declares if n + "_in" not in in_names}
    baseline_path = os.path.join(target_dir, BASELINE_REL)
    baseline = load_ratchet_baseline(baseline_path)
    rel_baseline = os.path.relpath(baseline_path, target_dir).replace('\\', '/')
    for name in sorted(actual_gap - baseline):
        rel_path, line_no = declares[name][0]
        violations.append({
            "file": rel_path,
            "line": line_no,
            "rule": f"CREATE_WITHOUT_CREATE_IN: `{name}` has no caller-allocated `{name}_in` placement constructor and is not pinned in {rel_baseline} (issue #412)."
        })
    for name in sorted(baseline - actual_gap):
        if name + "_in" in in_names:
            detail = f"already has `{name}_in`"
        elif name not in declares:
            detail = "is no longer declared"
        else:
            detail = "is no longer a gap"
        violations.append({
            "file": rel_baseline,
            "rule": f"STALE_CREATE_IN_BASELINE: `{name}` {detail}; remove it from the shrink-only ledger (issue #412)."
        })
    return violations

def check_directory(target_dir):
    violations = []

    header_files = []
    source_files = []
    # Fixtures are validated by the refutation suite; a target that is itself a
    # fixture has no `fixtures` segment below it and is scanned.
    for root, dirs, files in os.walk(target_dir):
        dirs[:] = [d for d in dirs if not d.startswith(".") and d not in PRUNE_DIRS]
        if skip_subtree(root, target_dir):
            continue
        for f in files:
            if f.endswith(('.h', '.hpp')):
                header_files.append(os.path.join(root, f))
            elif f.endswith(('.c', '.cpp')):
                source_files.append(os.path.join(root, f))

    declared_storages = {}

    for h_file in header_files:
        rel_path = os.path.relpath(h_file, target_dir).replace('\\', '/')
        try:
            with open(h_file, 'r', encoding='utf-8', errors='ignore') as f:
                content = f.read()
        except Exception:
            continue

        # Check for unaligned storage placeholder typedef
        for m in NON_ALIGNED_STORAGE_PAT.finditer(content):
            st_name = m.group(1)
            violations.append({
                "file": rel_path,
                "rule": f"Storage placeholder `{st_name}` must use `alignas(max_align_t)` / `_Alignas(max_align_t)` for safe physical alignment."
            })

        # Check for aligned storage placeholder typedefs
        for m in OPAQUE_STORAGE_TYPEDEF_PAT.finditer(content):
            st_name = m.group(1)
            if st_name not in declared_storages:
                declared_storages[st_name] = []
            declared_storages[st_name].append(h_file)

    source_static_asserts = set()
    
    for s_file in source_files:
        rel_path = os.path.relpath(s_file, target_dir).replace('\\', '/')
        try:
            with open(s_file, 'r', encoding='utf-8', errors='ignore') as f:
                c_content = f.read()
        except Exception:
            continue

        for m in STATIC_ASSERT_STORAGE_PAT.finditer(c_content):
            source_static_asserts.add(m.group(1))

        # Check for malloc/calloc calls inside _create_in functions.
        # Scan the real function body by brace matching instead of per line: the
        # previous line-based version reset brace_depth on the signature line and
        # then `continue`d, so a one-line body
        # `void *f_create_in(storage_t *s) { return malloc(32); }` was never
        # inspected (#410 audit §7, probe 4).
        for m in CREATE_IN_BODY_PAT.finditer(c_content):
            body_start = m.end() - 1  # position of '{'
            depth = 0
            i = body_start
            while i < len(c_content):
                ch = c_content[i]
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 0:
                        break
                i += 1
            body = c_content[body_start:i]
            if ALLOC_CALL_PAT.search(body):
                line_no = c_content.count("\n", 0, body_start) + 1
                violations.append(
                    {
                        "file": rel_path,
                        "line": line_no,
                        "rule": f"Placement constructor `{m.group(1)}` cannot call dynamic heap memory allocation.",
                    }
                )

    # Ensure every declared storage placeholder has a corresponding _Static_assert
    for st_name, h_paths in declared_storages.items():
        if st_name not in source_static_asserts:
            for h_p in h_paths:
                rel_h = os.path.relpath(h_p, target_dir).replace('\\', '/')
                violations.append({
                    "file": rel_h,
                    "rule": f"Storage placeholder `{st_name}` declared in header lacks mandatory `_Static_assert(sizeof(struct ...) <= sizeof({st_name}))` in implementation."
                })

    violations.extend(check_create_in_ratchet(target_dir))

    return violations

def main():
    parser = argparse.ArgumentParser(description="EdgeOS Caller-Allocated Storage & Opaque Encapsulation Guard")
    parser.add_argument("--root", default=".", help="Root directory to check")
    parser.add_argument("--update-baseline", action="store_true",
                        help="Regenerate the #412 create/create_in shrink-only baseline ledger")
    args = parser.parse_args()

    root_dir = os.path.abspath(args.root)
    if args.update_baseline:
        declares, in_names = collect_create_entries(root_dir)
        gap = {n for n in declares if n + "_in" not in in_names}
        baseline_path = os.path.join(root_dir, BASELINE_REL)
        write_ratchet_baseline(baseline_path, gap)
        print(f"📝 [CALLER_ALLOCATED_STORAGE_GUARD] baseline written: {len(gap)} create(s) without create_in -> {baseline_path}")
        return 0
    violations = check_directory(root_dir)

    if violations:
        print(f"❌ [CALLER_ALLOCATED_STORAGE_GUARD] Found {len(violations)} violation(s):")
        for v in violations:
            line_str = f":{v['line']}" if "line" in v else ""
            print(f"  - {v['file']}{line_str} => {v['rule']}")
        return 1
    else:
        print("✅ [CALLER_ALLOCATED_STORAGE_GUARD] Caller-Allocated Storage, alignment, and opaque encapsulation verified cleanly.")
        return 0

if __name__ == "__main__":
    sys.exit(main())
