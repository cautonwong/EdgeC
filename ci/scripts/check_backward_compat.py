#!/usr/bin/env python3
"""W2-07: single-root anti-fork and frozen external-contract guard.

Two rules, both mechanical:

1. No customer forks in the reusable layers. `#ifdef CUSTOMER_*`,
   `#if defined(CUSTOMER_*)` or `#ifdef CUSTOM_*` anywhere under
   foundation/, domain/, components/ or infra/ is a per-customer source fork;
   the single root must stay single (configuration belongs in data, not in
   the preprocessor).
2. The frozen external contract stays frozen: sdk/wit/app.v1.wit keeps
   `package edgeos:app@1.0.0;` and every v1 export, and every
   products/*/product.yaml declares a supported schema_version.
"""

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c_source_scan

TAG = "[BACKWARD_COMPAT]"

CUSTOMER_DEFINE = re.compile(
    r"^\s*#\s*(?:ifdef|elifdef)\s+(CUSTOM(?:ER)?_[A-Za-z0-9_]+)\b"
    r"|^\s*#\s*if\s+defined\s*\(?\s*(CUSTOM(?:ER)?_[A-Za-z0-9_]+)\b",
    re.MULTILINE,
)

WIT_PATH = os.path.join("sdk", "wit", "app.v1.wit")
WIT_PACKAGE = "edgeos:app@1.0.0"
FROZEN_EXPORTS = (
    "point-resolve",
    "point-read",
    "point-subscribe",
    "point-publish",
    "log",
    "now",
    "app-init",
    "app-on-event",
    "app-stop",
)
SUPPORTED_PRODUCT_SCHEMAS = {1}


def customer_forks(root):
    problems = []
    files = c_source_scan.require_nonempty(
        "BACKWARD_COMPAT",
        c_source_scan.iter_layer_files(root, c_source_scan.NON_TARGET_LAYERS, (".c", ".h")),
    )
    for rel, path in files:
        try:
            text = open(path, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        stripped = c_source_scan.strip_comments(text)
        for match in CUSTOMER_DEFINE.finditer(stripped):
            macro = match.group(1) or match.group(2)
            line = stripped.count("\n", 0, match.start()) + 1
            problems.append(f"{rel}:{line}: customer fork #{macro}")
    return problems


def wit_problems(root):
    path = os.path.join(root, WIT_PATH)
    if not os.path.isfile(path):
        return [f"{WIT_PATH}: missing frozen app ABI"]
    text = open(path, encoding="utf-8", errors="replace").read()
    problems = []
    package = re.search(r"^\s*package\s+([^;]+);", text, re.MULTILINE)
    if not package or package.group(1).strip() != WIT_PACKAGE:
        problems.append(f"{WIT_PATH}: package must stay {WIT_PACKAGE}")
    for export in FROZEN_EXPORTS:
        if not re.search(rf"\b{re.escape(export)}\s*:", text):
            problems.append(f"{WIT_PATH}: frozen v1 export missing: {export}")
    return problems


def product_schema_problems(root):
    products_dir = os.path.join(root, "products")
    if not os.path.isdir(products_dir):
        return [f"products/: missing"]
    problems = []
    found = 0
    for name in sorted(os.listdir(products_dir)):
        manifest = os.path.join(products_dir, name, "product.yaml")
        if not os.path.isfile(manifest):
            continue
        found += 1
        text = open(manifest, encoding="utf-8", errors="replace").read()
        match = re.search(r"^schema_version:\s*(\d+)\s*$", text, re.MULTILINE)
        if not match:
            problems.append(f"products/{name}/product.yaml: missing schema_version")
            continue
        version = int(match.group(1))
        if version not in SUPPORTED_PRODUCT_SCHEMAS:
            problems.append(
                f"products/{name}/product.yaml: schema_version {version} is not "
                f"supported (frozen set: {sorted(SUPPORTED_PRODUCT_SCHEMAS)})"
            )
    if not found:
        problems.append("products/: no product.yaml found")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    problems = customer_forks(root) + wit_problems(root) + product_schema_problems(root)
    if problems:
        for problem in problems:
            print(f"{TAG} {problem}")
        print(f"{TAG} FAIL: single-root/backward-compatibility contract is broken")
        return 1
    print(f"{TAG} clean: no customer forks; app.v1 frozen exports present; product schemas supported")
    return 0


if __name__ == "__main__":
    sys.exit(main())
