#!/usr/bin/env python3
"""Point-store purity and single-resolver guard.

Enforces the W1-02b invariants that compile flags cannot express:

* components/data_plane/point_store does not use libuv, zlog, SQLite3, /dev/shm, or heap
  allocation;
* components/data_plane/point_store has no mutable file-scope globals;
* only components/data_plane/point_store implements acl_resolver_* functions (cmd/
  product profiles stay data-only);
* no YAML/JSON runtime point table is referenced from the module.

A violation prints `POINT_STORE_PURITY` so the refutation suite can prove the
rule, not just a non-zero exit.
"""

import argparse
import os
import re
import sys

PREFIX = "[POINT_STORE_PURITY]"
MODULE = os.path.join("components", "data_plane", "point_store")
PRUNE_DIRS = {
    ".git",
    ".local",
    ".venv",
    ".vscode",
    ".code-review-graph",
    "build",
    "third-party",
    "node_modules",
    "docs",
    "web",
    "docker",
    "fixtures",
}
FORBIDDEN = (
    ("uv.h", "FORBIDDEN_DEPENDENCY", "components/data_plane/point_store must not use libuv"),
    ("zlog", "FORBIDDEN_DEPENDENCY", "components/data_plane/point_store must not use zlog"),
    ("sqlite3", "FORBIDDEN_DEPENDENCY", "components/data_plane/point_store must not use SQLite3"),
    ("/dev/shm", "FORBIDDEN_DEPENDENCY", "components/data_plane/point_store must not use /dev/shm"),
)
ALLOC_RE = re.compile(r"\b(?:malloc|calloc|realloc|strdup|strndup|aligned_alloc)\s*\(")
TABLE_RE = re.compile(r"\b(?:yaml|json)\b", re.IGNORECASE)
ACL_DEF_RE = re.compile(
    r"(?m)^[ \t]*(?!static\b)[A-Za-z_][A-Za-z0-9_*\s]*?\b(acl_resolver_[A-Za-z0-9_]+)\s*"
    r"\([^;{}]*\)\s*\{"
)
GLOBAL_RE = re.compile(
    r"^(?P<storage>static\s+|extern\s+)?(?P<const>const\s+)?(?:unsigned\s+)?"
    r"[A-Za-z_][A-Za-z0-9_]*(?:\s*\*)*\s+[A-Za-z_][A-Za-z0-9_]*\s*"
    r"(?:\[[^\]]*\])?\s*(?:=[^;]*)?;\s*$"
)


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def scan_module(root):
    module_dir = os.path.join(root, MODULE)
    violations = []
    if not os.path.isdir(module_dir):
        return violations
    for dirpath, dirnames, filenames in os.walk(module_dir):
        dirnames[:] = [d for d in dirnames if d not in PRUNE_DIRS]
        for name in sorted(filenames):
            if not name.endswith((".c", ".h", ".txt")):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, root).replace("\\", "/")
            with open(path, encoding="utf-8", errors="ignore") as handle:
                raw = handle.read()
            text = strip_comments(raw)
            lower = text.lower()
            for token, rule, detail in FORBIDDEN:
                if token.lower() in lower:
                    violations.append(f"{rel}|{rule}|{detail}")
            for match in ALLOC_RE.finditer(text):
                line = text.count("\n", 0, match.start()) + 1
                violations.append(f"{rel}:{line}|DYNAMIC_MEMORY|zero allocation in the module")
            for match in TABLE_RE.finditer(text):
                line = text.count("\n", 0, match.start()) + 1
                violations.append(
                    f"{rel}:{line}|RUNTIME_POINT_TABLE|no YAML/JSON point table at runtime"
                )
            if name.endswith(".c"):
                for line_no, line in enumerate(text.splitlines(), 1):
                    candidate = line.strip()
                    if (not line[:1].isspace() and candidate.endswith(";")
                            and "(" not in candidate and not candidate.startswith("#")
                            and not candidate.startswith("typedef")
                            and not candidate.startswith("_Static_assert")):
                        match = GLOBAL_RE.match(candidate)
                        if not match:
                            continue
                        if match.group("storage") == "extern" or match.group("const"):
                            continue
                        violations.append(
                            f"{rel}:{line_no}|MUTABLE_GLOBAL|"
                            "file-scope state must be caller-injected"
                        )
    return violations


def scan_duplicate_resolver(root):
    violations = []
    module_dir = os.path.abspath(os.path.join(root, MODULE))
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [
            d for d in dirnames
            if d not in PRUNE_DIRS and os.path.abspath(os.path.join(dirpath, d)) != module_dir
        ]
        for name in sorted(filenames):
            if not name.endswith(".c"):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, root).replace("\\", "/")
            with open(path, encoding="utf-8", errors="ignore") as handle:
                text = strip_comments(handle.read())
            for match in ACL_DEF_RE.finditer(text):
                line = text.count("\n", 0, match.start()) + 1
                violations.append(
                    f"{rel}:{line}|DUPLICATE_RESOLVER|"
                    f"{match.group(1)} must live only in components/data_plane/point_store"
                )
    return violations


def main():
    parser = argparse.ArgumentParser(description="Check point_store purity invariants.")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)

    violations = scan_module(root) + scan_duplicate_resolver(root)
    if violations:
        print(f"❌ {PREFIX} violations:")
        for violation in violations:
            print(f"   - {violation}")
        return 1
    print(f"✅ {PREFIX} clean: point_store is dependency-free, global-free, single-resolver.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
