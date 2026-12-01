#!/usr/bin/env python3
"""check_sbom_links.py - linked artifacts must be declared in the SBOM manifests.

Reads a linked-library list (one artifact file name per line) and requires
every artifact to appear in the `artifacts` list of ci/dependencies.json or
ci/local-components.json. The list is generated from a configured build:

  ninja -C <build> -t commands \\
    | grep -oE '\\.local/[^ "]*/lib/[^ "]+\\.(a|so(\\.[0-9.]+)?)' \\
    | xargs -n1 basename | sort -u > <build>/linked-libs.txt
  python3 ci/scripts/check_sbom_links.py --root . --linked-libs <build>/linked-libs.txt

Without --linked-libs the script reads <root>/linked-libs.txt (used by the
guard fixtures). The list must be non-empty and every line must be a bare
artifact file name: lines containing `/` or `\\` are rejected. Names are
compared by basename, so a same-named artifact declared for a different
package also satisfies the check (basename collision residual).
"""

import argparse
import json
import os
import sys


def _manifest_entries(path, key):
    with open(path, encoding="utf-8") as handle:
        return json.load(handle).get(key, [])


def main():
    parser = argparse.ArgumentParser(description="Check linked artifacts against the SBOM manifests")
    parser.add_argument("--root", required=True, help="Repository root")
    parser.add_argument("--linked-libs",
                        help="File with one linked artifact per line (default: <root>/linked-libs.txt)")
    args = parser.parse_args()

    linked_path = args.linked_libs or os.path.join(args.root, "linked-libs.txt")
    if not os.path.isfile(linked_path):
        print(f"❌ [SBOM_LINKS] missing linked-library list: {linked_path}")
        return 1
    try:
        declared = set()
        for rel, key in (("ci/dependencies.json", "dependencies"),
                         ("ci/local-components.json", "components")):
            for entry in _manifest_entries(os.path.join(args.root, rel), key):
                declared.update(entry.get("artifacts", []))
        with open(linked_path, encoding="utf-8") as handle:
            linked = set()
            path_lines = []
            for lineno, raw in enumerate(handle, 1):
                line = raw.strip()
                if not line:
                    continue
                if "/" in line or "\\" in line:
                    path_lines.append(
                        f"{linked_path}:{lineno}: expected a bare artifact name, got {line!r}")
                    continue
                linked.add(line)
    except (OSError, ValueError) as exc:
        print(f"❌ [SBOM_LINKS] {exc}")
        return 1

    if path_lines:
        print(f"❌ [SBOM_LINKS] {len(path_lines)} invalid linked-library line(s):")
        for problem in path_lines:
            print(f"  - {problem}")
        return 1
    if not linked:
        print(f"❌ [SBOM_LINKS] linked-library list is empty: {linked_path}")
        return 1

    undeclared = sorted(linked - declared)
    if undeclared:
        print(f"❌ [SBOM_LINKS] {len(undeclared)} linked artifact(s) missing from the SBOM manifests:")
        for name in undeclared:
            print(f"  - {name}")
        return 1
    print(f"✅ [SBOM_LINKS] {len(linked)} linked artifact(s) are declared in the SBOM manifests.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
