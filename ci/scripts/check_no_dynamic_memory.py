#!/usr/bin/env python3
"""
check_no_dynamic_memory.py - Zero heap allocation on real-time execution paths (AEP-792, #411)

Scope: *execution* functions - the callbacks, polling loops and per-event processors that
run on the hot path. Construction is allowed to allocate; execution is not.

Fixed in #411:

  * The function-name allow-list only matched `_step|_update|_process|_eval|_execute|_isr|
    _callback`. Real hot paths in this tree are named `_proc` (e.g.
    `_sink_proc` in standard_stages.c), so a `malloc` + `strdup` pair inside the event
    path was invisible (#410 audit §6.3).
  * Bodies are now brace-matched instead of tracked per line, so a body that opens and
    closes on one line is still scanned.

Allocations inside a *constructor* (`*_create*`, `*_init*`, `*_new*`, `*_load*`,
`*_open*`, `*_alloc*`, `*_ctor*`) are out of scope here and tracked by #412 instead.
"""

import sys
import os
import re
import glob
import argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import guard_baseline
from check_single_responsibility import _strip_comments_and_strings

HOTPATH_NAME = re.compile(
    r"\b(\w+_(?:step|update|process|eval|execute|isr|callback|proc|run|handle|tick|dispatch|poll|recv|on_event))\s*\("
)
CONSTRUCTOR_NAME = re.compile(r"\b(\w+_(?:create|init|new|alloc|load|open|ctor)\w*)\s*\(")
ALLOC_CALL = re.compile(r"\b(?:malloc|calloc|realloc|valloc|aligned_alloc|strdup|strndup)\s*\(")
# W2-01b wall: domain/ and components/ may not open files/sockets or create
# threads directly; resources are composed by the target and injected.
DIRECT_RESOURCE_CALL = re.compile(r"\b(open|openat|socket|pthread_create)\s*\(")
RT_ALLOC_OK = re.compile(r"^\s*//\s*rt-alloc-ok:\s*\S")

from c_source_scan import SHARED_PRUNE_DIRS, skip_subtree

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
} | SHARED_PRUNE_DIRS


def _iter_function_bodies(text):
    """Yield (name, start_offset, body) for each top-level function definition."""
    for m in re.finditer(r"\b(\w+)\s*\([^;{]*\)\s*\{", text):
        name = m.group(1)
        if name in ("if", "for", "while", "switch", "sizeof", "return"):
            continue
        brace_start = m.end() - 1
        depth = 0
        i = brace_start
        while i < len(text):
            if text[i] == "{":
                depth += 1
            elif text[i] == "}":
                depth -= 1
                if depth == 0:
                    break
            i += 1
        yield name, brace_start, text[brace_start : i + 1]


def check_file(file_path, repo_root):
    rel_path = os.path.relpath(file_path, repo_root).replace("\\", "/")
    violations = []
    try:
        text = open(file_path, "r", encoding="utf-8", errors="ignore").read()
    except OSError:
        return violations

    # Strip comments and literals together; a URL or a quoted '/*' must not
    # truncate the rest of the line or hide a real allocation.
    stripped = _strip_comments_and_strings(text)
    # Remove block comments for marker detection, keeping their newlines so
    # line numbers stay aligned. A marker inside /* ... */ is not a line comment.
    no_block = re.sub(
        r"/\*.*?\*/", lambda match: "\n" * match.group(0).count("\n"), text, flags=re.S
    )
    orig_lines = no_block.splitlines()

    for name, offset, body in _iter_function_bodies(stripped):
        if CONSTRUCTOR_NAME.search(name):
            continue
        if not HOTPATH_NAME.search(name + "("):
            continue
        start_line = stripped.count("\n", 0, offset) + 1
        if any(
            RT_ALLOC_OK.search(orig_lines[i])
            for i in range(start_line - 1, min(start_line + 2, len(orig_lines)))
        ):
            continue
        for alloc in ALLOC_CALL.finditer(body):
            line_no = stripped.count("\n", 0, offset + alloc.start()) + 1
            violations.append(
                {
                    "file": rel_path,
                    "location": f"{rel_path}:{line_no}",
                    "rule_id": "RT_ALLOC",
                    "detail": f"{name}() calls {alloc.group(0)}() on the execution path",
                    "fingerprint": guard_baseline.fingerprint(rel_path, "RT_ALLOC", name),
                    "issue": "#412",
                }
            )
    if rel_path.startswith(("domain/", "components/")):
        for call in DIRECT_RESOURCE_CALL.finditer(stripped):
            line_no = stripped.count("\n", 0, call.start()) + 1
            violations.append(
                {
                    "file": rel_path,
                    "location": f"{rel_path}:{line_no}",
                    "rule_id": "DIRECT_RESOURCE",
                    "detail": f"direct {call.group(1)}() in {rel_path}; inject the resource from targets/",
                    "fingerprint": guard_baseline.fingerprint(
                        rel_path, "DIRECT_RESOURCE", call.group(1)),
                    "issue": "W2-01b",
                }
            )
    return violations


def check_dynamic_memory(target_dir):
    target_dir = os.path.abspath(target_dir)
    violations = []
    for root, dirs, files in os.walk(target_dir):
        dirs[:] = [d for d in dirs if not d.startswith(".") and d not in PRUNE_DIRS]
        if skip_subtree(root, target_dir):
            continue
        for f in files:
            if f.endswith((".c", ".cpp")):
                violations.extend(check_file(os.path.join(root, f), target_dir))
    return violations


def main():
    parser = argparse.ArgumentParser(description="EdgeOS Zero-Dynamic-Memory-on-Hot-Path Guard")
    parser.add_argument("--root", default=".")
    parser.add_argument("--baseline", default=None)
    parser.add_argument("--update-baseline", action="store_true")
    args = parser.parse_args()

    root_dir = os.path.abspath(args.root)
    violations = check_dynamic_memory(root_dir)
    baseline_path = args.baseline or guard_baseline.baseline_path_for(__file__)
    return guard_baseline.apply(
        violations,
        baseline_path,
        args.update_baseline,
        "ZERO_DYNAMIC_MEMORY_GUARD",
        allow_missing_baseline=guard_baseline.is_selftest_fixture(root_dir),
    )


if __name__ == "__main__":
    sys.exit(main())
