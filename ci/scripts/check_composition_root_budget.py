#!/usr/bin/env python3
"""Per-target composition-root budgets (W2-01b wall 7).

Replaces the aggregate composition-root line ledger with falsifiable per-target
rules:

* every targets/<p>/app/main.c is <= the product's main_c_max_lines (<= 100);
* `getenv(` inside targets/ only appears in that target's config_load.c, inside
  its config loader function;
* `getenv(` in domain/, components/, foundation/ and infra/ is empty, except
  the NOTIFY_SOCKET read in infra/platform/sd_notify.c;
* with --build, each product binary is <= its declared binary_max_kib and the
  product manifest declares the RSS budget.
"""

import argparse
import json
import os
import re
import sys

PREFIX = "[TARGET_BUDGETS]"
FORBIDDEN_GETENV_ROOTS = ("domain", "components", "foundation", "infra")
GETENV_ALLOWLIST = {os.path.join("infra", "platform", "src", "edge_sd_notify.c"): {"NOTIFY_SOCKET"}}
DEFAULT_MAIN_MAX = 100
DEFAULT_BINARY_MAX_KIB = 8192
REQUIRED_BUDGETS = ("main_c_max_lines", "rss_max_mib", "binary_max_kib")


# W3-01: FTU and DTU share one unified composition root and one source file; the
# binary keeps the product-facing edge-<p> name.
UNIFIED_TARGETS = {
    "ftu": ("dist_terminal", "edge-ftu"),
    "dtu": ("dist_terminal", "edge-dtu"),
}


def product_manifests(root):
    base = os.path.join(root, "products")
    if not os.path.isdir(base):
        return []
    result = []
    for name in sorted(os.listdir(base)):
        path = os.path.join(base, name, "product.yaml")
        if os.path.isfile(path):
            result.append((name, path))
    return result


def parse_budgets(path):
    budgets = {}
    in_budgets = False
    for raw in open(path, encoding="utf-8", errors="ignore"):
        line = raw.split("#", 1)[0].rstrip()
        if not line.strip():
            continue
        if line.startswith("budgets:"):
            in_budgets = True
            continue
        if in_budgets:
            if not line.startswith((" ", "\t")):
                break
            key, _, value = line.strip().partition(":")
            if value.strip().isdigit():
                budgets[key.strip()] = int(value.strip())
    return budgets


def line_count(path):
    with open(path, encoding="utf-8", errors="ignore") as handle:
        return len(handle.read().splitlines())


def getenv_violations(root):
    problems = []
    for base in FORBIDDEN_GETENV_ROOTS:
        start = os.path.join(root, base)
        if not os.path.isdir(start):
            continue
        for dirpath, dirnames, filenames in os.walk(start):
            dirnames[:] = [d for d in dirnames if d not in (".git", "third_party", "tests")]
            for name in sorted(filenames):
                if not name.endswith((".c", ".h")):
                    continue
                path = os.path.join(dirpath, name)
                rel = os.path.relpath(path, root).replace(os.sep, "/")
                allowed = GETENV_ALLOWLIST.get(rel)
                for lineno, line in enumerate(
                        open(path, encoding="utf-8", errors="ignore"), 1):
                    if "getenv(" not in line:
                        continue
                    if allowed is not None and any(f'"{key}"' in line for key in allowed):
                        continue
                    problems.append(f"{rel}:{lineno}: getenv() outside the target config_load")
    targets = os.path.join(root, "targets")
    if os.path.isdir(targets):
        for dirpath, dirnames, filenames in os.walk(targets):
            dirnames[:] = [d for d in dirnames if d not in (".git", "tests")]
            for name in sorted(filenames):
                if not name.endswith((".c", ".h")):
                    continue
                path = os.path.join(dirpath, name)
                rel = os.path.relpath(path, root).replace(os.sep, "/")
                if "getenv(" not in open(path, encoding="utf-8", errors="ignore").read():
                    continue
                if name != "config_load.c":
                    problems.append(f"{rel}: getenv() must live in config_load.c")
                    continue
                text = open(path, encoding="utf-8", errors="ignore").read()
                for lineno, line in enumerate(text.splitlines(), 1):
                    if "getenv(" not in line:
                        continue
                    prefix = "\n".join(text.splitlines()[:lineno])
                    if not re.search(r"\b\w*config_load\s*\(", prefix):
                        problems.append(
                            f"{rel}:{lineno}: getenv() outside a config_load function")
    return problems


def main():
    parser = argparse.ArgumentParser(description="Per-target composition-root budgets.")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--build", help="build directory for binary-size budgets")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    problems = getenv_violations(root)

    for product, path in product_manifests(root):
        budgets = parse_budgets(path)
        missing = [key for key in REQUIRED_BUDGETS if key not in budgets]
        if missing:
            problems.append(f"products/{product}/product.yaml: missing budgets {missing}")
        target_dir, binary_name = UNIFIED_TARGETS.get(product, (product, product))
        main_path = os.path.join(root, "targets", target_dir, "app", "main.c")
        if not os.path.isfile(main_path):
            problems.append(f"targets/{target_dir}/app/main.c: missing")
            continue
        limit = min(budgets.get("main_c_max_lines", DEFAULT_MAIN_MAX), DEFAULT_MAIN_MAX)
        count = line_count(main_path)
        if count > limit:
            problems.append(f"targets/{target_dir}/app/main.c: {count} > {limit} lines")
        if args.build:
            binary = os.path.join(args.build, "products", product, "bin", binary_name)
            if not os.path.isfile(binary):
                problems.append(f"{binary}: missing for the binary-size budget")
            else:
                size_kib = (os.path.getsize(binary) + 1023) // 1024
                cap = budgets.get("binary_max_kib", DEFAULT_BINARY_MAX_KIB)
                if size_kib > cap:
                    problems.append(
                        f"{product} binary: {size_kib} KiB > {cap} KiB")
                print(f"ℹ️  {product}: main.c {count} lines, binary {size_kib} KiB, "
                      f"rss budget {budgets.get('rss_max_mib')} MiB")

    if problems:
        print(f"❌ {PREFIX} {len(problems)} violation(s):")
        for problem in problems:
            print(f"  - {problem}")
        return 1
    print(f"✅ {PREFIX} per-target main.c/getenv/binary budgets clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
