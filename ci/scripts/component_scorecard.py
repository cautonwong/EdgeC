#!/usr/bin/env python3
"""Component scorecard: rerunnable counts for the refactor's ten axes.

The value of this script is the baseline. Run it before a change and after,
and compare the JSON. It reports; it does not fail the build yet.
"""

import argparse
import json
import re
import sys
from pathlib import Path

from c_source_scan import (
    NON_TARGET_LAYERS,
    SIX_LAYER_ROOTS,
    iter_layer_files,
    iter_public_headers,
    skip_subtree,
)

# The component layer replaced the old module tree; targets/ are the roots.
COMPONENT_LAYERS = tuple(
    layer for layer in NON_TARGET_LAYERS if layer == "components"
)
COMPOSITION_LAYERS = tuple(
    layer for layer in SIX_LAYER_ROOTS if layer == "targets"
)

HEAP_RE = re.compile(r"\b(malloc|calloc|realloc|strdup)\s*\(")
THREAD_RE = re.compile(r"\b(uv_thread_create|pthread_create)\s*\(")
GETENV_RE = re.compile(r"\bgetenv\s*\(")
STRUCT_RE = re.compile(r"^[ \t]*struct\s+[A-Za-z_][A-Za-z0-9_]*\s*\{", re.MULTILINE)
APP_LIB_RE = re.compile(r"^[ \t]*target_link_libraries\s*\([^)]*_app_lib", re.MULTILINE)

PRODUCT_CMAKE = [
    Path("targets/dcu/app/CMakeLists.txt"),
    Path("targets/iems/app/CMakeLists.txt"),
]
MODULE_NAMES = [
    "edge_bootstrap", "edge_io", "edge_core", "edge_codec",
    "edge_stream", "edge_infra", "edge_infra_security",
    "edge_ai", "edge_battery", "edge_power", "edge_runtime",
]


def layer_files(root, layers, suffixes):
    base = str(root)
    return [
        Path(path)
        for _rel, path in iter_layer_files(base, layers, suffixes)
        if not skip_subtree(path, base)
    ]


def test_registration_text(root):
    """Test registrations live in tests/CMakeLists.txt and tests/suites/*.cmake."""
    paths = [root / "tests" / "CMakeLists.txt"]
    paths += sorted((root / "tests" / "suites").glob("*.cmake"))
    return "\n".join(read(p) for p in paths if p.exists())


def read(p):
    try:
        return p.read_text(encoding="utf-8", errors="ignore")
    except OSError:
        return ""


def count_matches(paths, regex):
    return sum(len(regex.findall(read(p))) for p in paths)


def count_files_containing(paths, needle):
    return sum(1 for p in paths if needle in read(p))


def include_headers(root):
    return [Path(path) for _rel, path in iter_public_headers(str(root))]


def lines_in(p):
    if not p.exists():
        return 0
    return len(p.read_text(encoding="utf-8", errors="ignore").splitlines())


def pinned_debt(root):
    total = 0
    for p in sorted((root / "ci/baseline").glob("check_*.txt")):
        for line in read(p).splitlines():
            line = line.strip()
            if line and not line.startswith("#"):
                total += 1
    return total


def composition_root_lines(root):
    matrix = root / "ci/baseline/architecture_graph.json"
    if matrix.exists():
        entries = json.loads(read(matrix)).get("composition_roots", [])
        paths = [entry["path"] if isinstance(entry, dict) else entry for entry in entries]
    else:
        listing = root / "ci/composition_roots.txt"
        if not listing.exists():
            return 0
        paths = [
            line.strip()
            for line in read(listing).splitlines()
            if line.strip() and not line.startswith("#")
        ]
    return sum(lines_in(root / path) for path in paths if path.startswith("targets/"))


def modules_linked_by_all_products(root):
    shared = []
    for module in MODULE_NAMES:
        hits = sum(1 for p in PRODUCT_CMAKE if module in read(root / p))
        if hits == 3:
            shared.append(module)
    return shared


def collect(root):
    c_files = layer_files(root, COMPONENT_LAYERS, (".c",))
    h_files = layer_files(root, COMPONENT_LAYERS, (".h",))
    public_headers = include_headers(root)

    metrics = {
        "datahub_files": {
            "value": count_files_containing(c_files + h_files, "datahub"),
            "unit": "files",
            "evidence": "components/**/*.{c,h}",
        },
        "public_structs": {
            "value": count_matches(public_headers, STRUCT_RE),
            "unit": "structs",
            "evidence": "components/**/include/**/*.h, domain/**/include/**/*.h, "
                        "infra/**/include/**/*.h, foundation/include/**/*.h",
        },
        "heap_calls": {
            "value": count_matches(c_files, HEAP_RE),
            "unit": "calls",
            "evidence": "components/**/*.c",
        },
        "thread_creations": {
            "value": count_matches(c_files, THREAD_RE),
            "unit": "calls",
            "evidence": "components/**/*.c",
        },
        "getenv_calls": {
            "value": count_matches(
                c_files + layer_files(root, COMPOSITION_LAYERS, (".c",)),
                GETENV_RE,
            ),
            "unit": "calls",
            "evidence": "components/**/*.c, targets/**/*.c",
        },
        "test_app_lib_links": {
            "value": len(APP_LIB_RE.findall(test_registration_text(root))),
            "unit": "targets",
            "evidence": "tests/CMakeLists.txt, tests/suites/*.cmake",
        },
        "shared_module_links": {
            "value": len(modules_linked_by_all_products(root)),
            "unit": "modules",
            "evidence": ", ".join(modules_linked_by_all_products(root)),
        },
        "composition_root_lines": {
            "value": composition_root_lines(root),
            "unit": "lines",
            "evidence": "ci/baseline/architecture_graph.json composition_roots",
        },
        "pinned_debt_items": {
            "value": pinned_debt(root),
            "unit": "items",
            "evidence": "ci/baseline/check_*.txt",
        },
    }
    return metrics


def main():
    parser = argparse.ArgumentParser(description="Print the component refactor scorecard.")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--json", action="store_true", help="emit JSON")
    args = parser.parse_args()

    root = Path(args.root).resolve()
    metrics = collect(root)

    if args.json:
        json.dump(metrics, sys.stdout, indent=2, sort_keys=True)
        sys.stdout.write("\n")
        return 0

    width = max(len(name) for name in metrics)
    print(f"{'axis'.ljust(width)}  {'value':>7}  unit")
    for name in sorted(metrics):
        item = metrics[name]
        print(f"{name.ljust(width)}  {item['value']:>7}  {item['unit']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
