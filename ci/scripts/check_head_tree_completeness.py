#!/usr/bin/env python3
"""check_head_tree_completeness.py - HEAD must contain the whole repository.

Incident 2026-12-01: commits d6d6f0ed and c87e5943 contained only AGENTS.md
(one path). They came from a `git worktree add --no-checkout` worktree with
sparse-checkout: its index held only the sparse paths, and committing from
it recorded a one-file tree. Merging such a commit deleted 5797 files from
main (restored at bf13eb59). Never commit from a --no-checkout/sparse
worktree; this guard refuses any HEAD tree that looks like that shape.

Live mode reads `git -C <root> ls-tree -r --name-only HEAD` and requires:
- AGENTS.md present;
- every directory in REQUIRED_DIRS non-empty;
- at least MIN_FILES paths (main had 5797 at the 2026-12-01 recovery).

--selftest replays in-memory path lists (no temporary repository, no /tmp
writes): the d6d6f0ed shape (single AGENTS.md), a missing required
directory, a single unknown path, and a 4999-path tree must all be
rejected; a complete >=MIN_FILES tree must pass.
"""

import argparse
import os
import subprocess
import sys

MIN_FILES = 5000  # review before lowering: main had 5797 paths at the 2026-12-01 recovery
REQUIRED_FILES = ("AGENTS.md",)
REQUIRED_DIRS = ("targets", "components", "domain", "infra", "foundation", "tests", "ci",
                  "docs", "contracts")
PREFIX = "[HEAD_TREE]"


def _violations(paths):
    paths = list(paths)
    problems = []
    for name in REQUIRED_FILES:
        if name not in paths:
            problems.append(f"missing required file `{name}`")
    for top in REQUIRED_DIRS:
        if not any(path.startswith(f"{top}/") for path in paths):
            problems.append(f"required directory `{top}/` has no files")
    if len(paths) < MIN_FILES:
        problems.append(f"only {len(paths)} path(s) in the tree; minimum is {MIN_FILES}")
    return problems


def _head_paths(root):
    try:
        result = subprocess.run(
            ["git", "-C", root, "ls-tree", "-r", "--name-only", "HEAD"],
            capture_output=True, text=True, check=False)
    except OSError as exc:
        raise RuntimeError(f"cannot run git: {exc}") from exc
    if result.returncode != 0:
        raise RuntimeError(result.stderr.strip() or "git ls-tree failed")
    return [line for line in result.stdout.splitlines() if line]


def _selftest():
    good = ["AGENTS.md"]
    for index in range(MIN_FILES - 1):
        good.append(f"{REQUIRED_DIRS[index % len(REQUIRED_DIRS)]}/f{index}.c")

    others = tuple(name for name in REQUIRED_DIRS if name != "components")
    no_modules = ["AGENTS.md"]
    for index in range(MIN_FILES):
        no_modules.append(f"{others[index % len(others)]}/f{index}.c")

    cases = (
        ("complete tree", good, True),
        ("only AGENTS.md (d6d6f0ed shape)", ["AGENTS.md"], False),
        ("required directory missing (components/)", no_modules, False),
        ("single unknown path", ["README.md"], False),
        ("4999 paths", good[:-1], False),
    )
    failures = 0
    for name, paths, expect_ok in cases:
        problems = _violations(paths)
        ok = not problems
        if ok == expect_ok:
            verdict = "passed" if ok else f"rejected: {problems[0]}"
            print(f"  ✅ [SELFTEST_PASS] {name}: {verdict}")
        else:
            print(f"❌ [SELFTEST_FAIL] {name}: expected "
                  f"{'pass' if expect_ok else 'rejection'}, got "
                  f"{'pass' if ok else 'rejection'}")
            failures += 1
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(
        description="Check that HEAD contains the whole repository tree")
    parser.add_argument("--root", default=".", help="Repository root (live mode)")
    parser.add_argument("--selftest", action="store_true",
                        help="Replay in-memory positive/negative path lists")
    args = parser.parse_args()

    if args.selftest:
        return _selftest()

    try:
        paths = _head_paths(os.path.abspath(args.root))
    except (OSError, RuntimeError) as exc:
        print(f"❌ {PREFIX} cannot read HEAD tree: {exc}")
        return 1
    problems = _violations(paths)
    if problems:
        print(f"❌ {PREFIX} HEAD tree is incomplete ({len(paths)} path(s)):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"✅ {PREFIX} HEAD tree has {len(paths)} path(s); AGENTS.md and all "
          f"required directories are present.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
