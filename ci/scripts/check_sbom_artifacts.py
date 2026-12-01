#!/usr/bin/env python3
"""check_sbom_artifacts.py - every declared SBOM artifact must exist on disk.

Reads `ci/dependencies.json` (dependencies[].artifacts) and
`ci/local-components.json` (components[].artifacts). For a component that
originates from the vendored prefix, each artifact must exist in both
`.local/linux-x86_64/` and `.local/linux-aarch64/` under `lib/` or `bin/`.

Rules that are deliberately explicit:
- `source: system` components (e.g. OpenSSL) are not vendored in .local; they
  are skipped with a counted note instead of silently passing.
- An entry with a `path` field resolves artifacts under `<root>/<path>`
  (repo-relative vendored trees); `path` must be relative and resolve inside
  the repository root.
- `artifacts` must be a list of non-empty strings.
- Artifact names containing `/` are rejected as unsafe.
- Artifact files whose realpath (symlinks resolved) leaves the repository root
  are rejected; internal symlinks (e.g. versioned `.so -> .so.1`) stay valid.
"""

import argparse
import json
import os
import sys

PREFIXES = ("linux-x86_64", "linux-aarch64")
PREFIX_DIRS = ("lib", "bin")
PREFIX = "[SBOM_ARTIFACTS]"


def _load(path, key, problems):
    if not os.path.isfile(path):
        problems.append(f"missing file: {path}")
        return []
    try:
        with open(path, encoding="utf-8") as handle:
            return json.load(handle).get(key, [])
    except (OSError, ValueError) as exc:
        problems.append(f"invalid JSON in {path}: {exc}")
        return []


def _base_inside_root(root, base):
    """True when `base` is relative and its real target stays under `root`."""
    if not isinstance(base, str) or not base or os.path.isabs(base):
        return False
    root_real = os.path.realpath(root)
    target = os.path.realpath(os.path.join(root_real, base))
    try:
        return os.path.commonpath((root_real, target)) == root_real
    except ValueError:
        return False


def _file_inside_root(root, path):
    """True when the file's real target stays under `root` (symlinks resolved)."""
    root_real = os.path.realpath(root)
    target = os.path.realpath(path)
    try:
        return os.path.commonpath((root_real, target)) == root_real
    except ValueError:
        return False


def _artifact_exists(root, entry, artifact):
    if "/" in artifact or artifact in ("", ".", ".."):
        return False
    base = entry.get("path")
    if base:
        path = os.path.join(root, base, artifact)
        return os.path.isfile(path) and _file_inside_root(root, path)
    for arch in PREFIXES:
        prefix = os.path.join(root, ".local", arch)
        if not any(
                os.path.isfile(path) and _file_inside_root(root, path)
                for path in (os.path.join(prefix, sub, artifact) for sub in PREFIX_DIRS)):
            return False
    return True


def main():
    parser = argparse.ArgumentParser(description="Check SBOM artifacts against the vendored prefix")
    parser.add_argument("--root", required=True, help="Repository root")
    args = parser.parse_args()

    problems = []
    entries = _load(os.path.join(args.root, "ci/dependencies.json"), "dependencies", problems)
    entries += _load(os.path.join(args.root, "ci/local-components.json"), "components", problems)

    checked = 0
    system_skipped = 0
    for entry in entries:
        name = entry.get("name", "<unnamed>")
        source = entry.get("source", "local-prefix")
        artifacts = entry.get("artifacts", [])
        if not isinstance(artifacts, list) or not all(
                isinstance(artifact, str) and artifact for artifact in artifacts):
            problems.append(f"{name}: `artifacts` must be a list of non-empty strings")
            continue
        if entry.get("path") is not None and not _base_inside_root(args.root, entry["path"]):
            problems.append(
                f"{name}: `path` must be a repo-relative directory inside the root: "
                f"{entry['path']!r}")
            continue
        if source == "system":
            system_skipped += len(artifacts)
            continue
        if source != "local-prefix":
            problems.append(f"{name}: unsupported source `{source}`")
            continue
        for artifact in artifacts:
            checked += 1
            if not _artifact_exists(args.root, entry, artifact):
                if entry.get("path"):
                    where = f"{entry['path']}/{artifact}"
                else:
                    where = f".local/<arch>/{{lib|bin}}/{artifact}"
                problems.append(f"{name}: artifact `{artifact}` missing (expected {where})")

    if problems:
        print(f"❌ {PREFIX} {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"✅ {PREFIX} {checked} artifact(s) exist in both prefixes "
          f"({system_skipped} system artifact(s) skipped).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
