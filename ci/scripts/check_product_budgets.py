#!/usr/bin/env python3
"""Enforce products/<p>/product.yaml binary budgets against built artifacts.

Single source of truth: `budgets.binary_max_kib` in each product.yaml.
Caliber: Release build, stripped size (same caliber as
scripts/check_binary_sizes.sh, whose hard-coded 5 MiB warn / 8 MiB error
thresholds silently passed products that exceed their declared budget).

A product over budget fails unless ci/baseline/product_budget_waivers.json
registers an unexpired waiver for it. A waiver is explicit debt, not a pass:
it prints a loud warning on every run, and fails the gate when it expires
or when the binary grows past the waiver ceiling (shrink-only).

`budgets.rss_max_mib` is a runtime property and is not gated here; it is
reported for visibility only.

--selftest replays synthetic trees (no build needed): under-budget pass,
over-budget fail, waived over-budget warn-pass, ceiling breach fail,
expired waiver fail, missing artifact fail.
"""

import argparse
import datetime
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

WAIVERS_REL = os.path.join("ci", "baseline", "product_budget_waivers.json")


def load_product_budgets(root):
    budgets = {}
    for manifest in sorted(glob.glob(os.path.join(root, "products", "*", "product.yaml"))):
        product = os.path.basename(os.path.dirname(manifest))
        with open(manifest, encoding="utf-8") as handle:
            text = handle.read()
        binary = re.search(r"^\s*binary_max_kib:\s*(\d+)", text, re.M)
        rss = re.search(r"^\s*rss_max_mib:\s*(\d+)", text, re.M)
        budgets[product] = {
            "binary_max_kib": int(binary.group(1)) if binary else None,
            "rss_max_mib": int(rss.group(1)) if rss else None,
        }
    return budgets


def load_waivers(root):
    path = os.path.join(root, WAIVERS_REL)
    if not os.path.exists(path):
        return {}
    with open(path, encoding="utf-8") as handle:
        data = json.load(handle)
    return {entry["product"]: entry for entry in data.get("waivers", [])}


def artifact_path(build, product):
    for name in (product, f"edge-{product}"):
        candidate = os.path.join(build, "products", product, "bin", name)
        if os.path.exists(candidate):
            return candidate
    return None


def stripped_size_kib(path):
    """Stripped size in KiB; falls back to raw size when strip is unusable."""
    raw = os.path.getsize(path)
    strip = shutil.which("strip")
    if not strip:
        return raw / 1024, False
    with tempfile.TemporaryDirectory() as tmp:
        copy = os.path.join(tmp, "artifact")
        shutil.copyfile(path, copy)
        result = subprocess.run([strip, copy], capture_output=True)
        if result.returncode != 0:
            return raw / 1024, False
        return os.path.getsize(copy) / 1024, True


def check(root, build, today=None, allow_missing=False):
    today = today or datetime.date.today()
    budgets = load_product_budgets(root)
    if not budgets:
        print("❌ [PRODUCT_BUDGET] no products/*/product.yaml found")
        return 1
    waivers = load_waivers(root)
    problems = []
    for product in sorted(budgets):
        budget = budgets[product]["binary_max_kib"]
        if budget is None:
            problems.append(f"{product}: no budgets.binary_max_kib declared")
            continue
        artifact = artifact_path(build, product)
        if artifact is None:
            if allow_missing:
                print(f"⚠️  [PRODUCT_BUDGET] {product}: artifact missing, skipped "
                      f"(--allow-missing); budget {budget} KiB not verified")
            else:
                problems.append(
                    f"{product}: artifact missing under {build}/products/{product}/bin/ "
                    f"(budget {budget} KiB unverified; pass --allow-missing only for "
                    f"partial local builds)")
            continue
        size_kib, stripped = stripped_size_kib(artifact)
        caliber = "stripped" if stripped else "raw (strip unavailable)"
        rss = budgets[product]["rss_max_mib"]
        line = (f"{product}: {size_kib:,.0f} KiB ({caliber}) vs budget "
                f"{budget:,} KiB (rss_max_mib={rss}, runtime-only, not gated)")
        if size_kib <= budget:
            print(f"✅ [PRODUCT_BUDGET] {line}")
            if product in waivers:
                print(f"⚠️  [PRODUCT_BUDGET] {product}: within budget; waiver in "
                      f"{WAIVERS_REL} is no longer needed and must be removed")
            continue
        over_pct = (size_kib / budget - 1) * 100
        waiver = waivers.get(product)
        if waiver is None:
            problems.append(f"{line} — OVER BUDGET by {over_pct:.0f}%, no waiver registered")
            continue
        expires = datetime.date.fromisoformat(waiver["expires"])
        ceiling = waiver["ceiling_kib"]
        if today > expires:
            problems.append(
                f"{line} — OVER BUDGET by {over_pct:.0f}%, waiver EXPIRED {expires} "
                f"(target {waiver['target_kib']:,} KiB; {waiver['exit_condition']})")
        elif size_kib > ceiling:
            problems.append(
                f"{line} — OVER BUDGET by {over_pct:.0f}% and past waiver ceiling "
                f"{ceiling:,} KiB (registered observed {waiver['observed_kib']:,} KiB); "
                f"waivers are shrink-only")
        else:
            print(f"::warning::[PRODUCT_BUDGET] {line} — OVER BUDGET by {over_pct:.0f}%, "
                  f"waived until {expires} (ceiling {ceiling:,} KiB, target "
                  f"{waiver['target_kib']:,} KiB). {waiver['reason']}")
            print(f"⚠️⚠️ [PRODUCT_BUDGET WAIVER] {product} exceeds its declared budget; "
                  f"this is registered debt, not a pass. Exit: {waiver['exit_condition']}")
    if problems:
        print("❌ [PRODUCT_BUDGET] violations:")
        for problem in problems:
            print(f"   - {problem}")
        return 1
    print("✅ [PRODUCT_BUDGET] gate satisfied (waivers, if any, warned above).")
    return 0


def _synthetic_tree(tmp, size_bytes, waiver=None):
    root = os.path.join(tmp, "root")
    build = os.path.join(tmp, "build")
    os.makedirs(os.path.join(root, "products", "iems"))
    os.makedirs(os.path.join(build, "products", "iems", "bin"))
    os.makedirs(os.path.join(root, "ci", "baseline"))
    with open(os.path.join(root, "products", "iems", "product.yaml"), "w") as handle:
        handle.write("product: iems\nbudgets:\n  rss_max_mib: 64\n  binary_max_kib: 4096\n")
    if size_bytes is not None:
        with open(os.path.join(build, "products", "iems", "bin", "iems"), "wb") as handle:
            handle.write(b"\0" * size_bytes)
    if waiver is not None:
        with open(os.path.join(root, WAIVERS_REL), "w") as handle:
            json.dump({"waivers": [waiver]}, handle)
    return root, build


def selftest():
    kib = 1024
    waiver = {
        "product": "iems", "budget_kib": 4096, "observed_kib": 5841,
        "ceiling_kib": 6144, "target_kib": 4096, "expires": "2027-03-31",
        "reason": "synthetic", "exit_condition": "synthetic",
    }
    cases = [
        ("under budget passes", 3000 * kib, None, "2026-12-28", 0),
        ("over budget without waiver fails", 5841 * kib, None, "2026-12-28", 1),
        ("over budget with waiver warn-passes", 5841 * kib, waiver, "2026-12-28", 0),
        ("past waiver ceiling fails", 7000 * kib, waiver, "2026-12-28", 1),
        ("expired waiver fails", 5841 * kib, waiver, "2027-04-01", 1),
        ("missing artifact fails", None, waiver, "2026-12-28", 1),
    ]
    failures = 0
    for name, size, wv, today, expected in cases:
        with tempfile.TemporaryDirectory() as tmp:
            root, build = _synthetic_tree(tmp, size, wv)
            got = check(root, build, today=datetime.date.fromisoformat(today))
        status = "ok" if got == expected else "MISMATCH"
        if got != expected:
            failures += 1
        print(f"  [{status}] selftest: {name} (rc={got}, expected {expected})")
    if failures:
        print(f"❌ [PRODUCT_BUDGET] selftest {failures} case(s) mismatched")
        return 1
    print("✅ [PRODUCT_BUDGET] selftest passed (6 cases).")
    return 0


def main():
    parser = argparse.ArgumentParser(description="Check product binary budgets.")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--build", default="build", help="build directory")
    parser.add_argument("--allow-missing", action="store_true",
                        help="partial local builds only; CI must not use this")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    return check(os.path.abspath(args.root), os.path.abspath(args.build),
                 allow_missing=args.allow_missing)


if __name__ == "__main__":
    sys.exit(main())
