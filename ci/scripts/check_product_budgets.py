#!/usr/bin/env python3
"""Enforce products/<p>/product.yaml binary budgets against built artifacts.

Single source of truth: `budgets.binary_max_kib` in each product.yaml.
Caliber: Release build, stripped size (same caliber as
scripts/check_binary_sizes.sh, whose hard-coded 5 MiB warn / 8 MiB error
thresholds silently passed products that exceed their declared budget).

A product over budget fails unless ci/baseline/product_budget_waivers.json
registers an unexpired waiver for it. A waiver is explicit debt, not a pass:
it prints a loud warning on every run, and fails the gate when it expires
or when the binary grows past the waiver ceiling (shrink-only). Waiver
entries are schema-validated on load (known product, ISO expiry date,
positive-integer KiB fields, all required fields present); an invalid
waiver fails the gate instead of being silently ignored or crashing.

Strip tool selection: --strip wins, then the STRIP environment variable,
then the artifact's ELF e_machine (aarch64 -> aarch64-linux-gnu-strip,
x86_64 -> strip). There is no raw-size fallback: a missing strip tool, an
unsupported/non-ELF artifact, or a strip failure is an explicit
STRIP_FAILED gate failure, because raw size is a different caliber than
the declared stripped budget.

`budgets.rss_max_mib` is a runtime property and is not gated here; it is
reported for visibility only.

--selftest replays synthetic trees (no build needed): under-budget pass,
over-budget fail, waived over-budget warn-pass, ceiling breach fail,
expired waiver fail, missing artifact fail, strip failure/missing-tool/
e_machine selection, and waiver schema rejection.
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

# ELF e_machine -> strip tool for the stripped-size caliber.
STRIP_BY_MACHINE = {
    183: "aarch64-linux-gnu-strip",  # EM_AARCH64
    62: "strip",                     # EM_X86_64
}

WAIVER_REQUIRED_FIELDS = (
    "product", "budget_kib", "observed_kib", "ceiling_kib", "target_kib",
    "expires", "reason", "exit_condition",
)
WAIVER_POSITIVE_INT_FIELDS = (
    "budget_kib", "observed_kib", "ceiling_kib", "target_kib",
)


class StripError(Exception):
    """Stripped size cannot be measured in the declared caliber."""


class WaiverError(Exception):
    """product_budget_waivers.json does not match the waiver schema."""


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


def load_waivers(root, known_products):
    """Load and schema-validate waivers; raise WaiverError on any defect.

    known_products is the set of products with a products/<p>/product.yaml
    budget manifest: a waiver for anything else can never be enforced and
    is rejected rather than carried as dead debt.
    """
    path = os.path.join(root, WAIVERS_REL)
    if not os.path.exists(path):
        return {}
    try:
        with open(path, encoding="utf-8") as handle:
            data = json.load(handle)
    except (OSError, ValueError) as exc:
        raise WaiverError(f"{WAIVERS_REL}: cannot read waivers: {exc}") from exc
    if not isinstance(data, dict) or not isinstance(data.get("waivers"), list):
        raise WaiverError(f"{WAIVERS_REL}: top level must be an object with a "
                          f"'waivers' list")
    waivers = {}
    for index, entry in enumerate(data["waivers"]):
        where = f"{WAIVERS_REL} waivers[{index}]"
        if not isinstance(entry, dict):
            raise WaiverError(f"{where}: waiver must be an object")
        missing = [f for f in WAIVER_REQUIRED_FIELDS if f not in entry]
        if missing:
            raise WaiverError(f"{where}: missing required field(s): "
                              f"{', '.join(missing)}")
        product = entry["product"]
        if not isinstance(product, str) or product not in known_products:
            raise WaiverError(
                f"{where}: product {product!r} is not a known product under "
                f"products/ (known: {', '.join(sorted(known_products))})")
        if product in waivers:
            raise WaiverError(f"{where}: duplicate waiver for product {product!r}")
        expires = entry["expires"]
        if not isinstance(expires, str) or not re.fullmatch(
                r"\d{4}-\d{2}-\d{2}", expires):
            raise WaiverError(f"{where}: expires {expires!r} is not an ISO "
                              f"date (YYYY-MM-DD)")
        try:
            datetime.date.fromisoformat(expires)
        except ValueError as exc:
            raise WaiverError(f"{where}: expires {expires!r} is not a valid "
                              f"calendar date: {exc}") from exc
        for field in WAIVER_POSITIVE_INT_FIELDS:
            value = entry[field]
            # type() is int also rejects bool (an int subclass) and floats
            # that happen to be integral: KiB fields are declared integers.
            if type(value) is not int or value <= 0:
                raise WaiverError(f"{where}: {field} must be a positive "
                                  f"integer, got {value!r}")
        for field in ("reason", "exit_condition"):
            if not isinstance(entry[field], str) or not entry[field].strip():
                raise WaiverError(f"{where}: {field} must be a non-empty string")
        waivers[product] = entry
    return waivers


def artifact_path(build, product):
    for name in (product, f"edge-{product}"):
        candidate = os.path.join(build, "products", product, "bin", name)
        if os.path.exists(candidate):
            return candidate
    return None


def elf_machine(path):
    """ELF e_machine of path; StripError when it is not a readable ELF."""
    try:
        with open(path, "rb") as handle:
            header = handle.read(20)
    except OSError as exc:
        raise StripError(f"cannot read artifact {path}: {exc}") from exc
    if len(header) < 20 or header[:4] != b"\x7fELF":
        raise StripError(
            f"{path} is not an ELF file; cannot select a strip tool by "
            f"e_machine (pass --strip or set STRIP to measure it explicitly)")
    ei_data = header[5]
    if ei_data == 1:
        byteorder = "little"
    elif ei_data == 2:
        byteorder = "big"
    else:
        raise StripError(f"{path}: invalid ELF EI_DATA={ei_data}")
    return int.from_bytes(header[18:20], byteorder)


def resolve_strip(path, strip_arg=None):
    """Strip tool for path: --strip > $STRIP > ELF e_machine selection.

    Raises StripError when the chosen tool cannot be found: measuring raw
    size instead would silently change the budget caliber.
    """
    explicit = strip_arg or os.environ.get("STRIP") or None
    if explicit:
        resolved = shutil.which(explicit)
        if not resolved:
            source = "--strip" if strip_arg else "STRIP environment variable"
            raise StripError(f"strip tool {explicit!r} (from {source}) not "
                             f"found or not executable")
        return resolved
    machine = elf_machine(path)
    tool = STRIP_BY_MACHINE.get(machine)
    if tool is None:
        raise StripError(
            f"{path}: unsupported ELF e_machine={machine}; no strip tool "
            f"known for it (pass --strip or set STRIP)")
    resolved = shutil.which(tool)
    if not resolved:
        raise StripError(
            f"strip tool {tool!r} for ELF e_machine={machine} ({path}) not "
            f"found in PATH; install it or pass --strip / set STRIP")
    return resolved


def stripped_size_kib(path, strip_arg=None):
    """(stripped size in KiB, strip tool used); StripError on any failure.

    Never falls back to raw size: that is a different caliber than the
    declared stripped budget and would mask exactly the overruns this
    gate exists to catch.
    """
    strip = resolve_strip(path, strip_arg)
    with tempfile.TemporaryDirectory() as tmp:
        copy = os.path.join(tmp, "artifact")
        shutil.copyfile(path, copy)
        result = subprocess.run([strip, copy], capture_output=True, text=True)
        if result.returncode != 0:
            detail = (result.stderr or result.stdout or "").strip()
            raise StripError(
                f"{strip} failed on {path} (rc={result.returncode})"
                + (f": {detail}" if detail else "")
                + "; refusing to fall back to raw size")
        return os.path.getsize(copy) / 1024, strip


def check(root, build, today=None, allow_missing=False, strip=None):
    today = today or datetime.date.today()
    budgets = load_product_budgets(root)
    if not budgets:
        print("❌ [PRODUCT_BUDGET] no products/*/product.yaml found")
        return 1
    try:
        waivers = load_waivers(root, set(budgets))
    except WaiverError as exc:
        print(f"❌ [PRODUCT_BUDGET] invalid waiver schema: {exc}")
        return 1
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
        try:
            size_kib, strip_tool = stripped_size_kib(artifact, strip)
        except StripError as exc:
            problems.append(f"{product}: STRIP_FAILED: {exc}")
            continue
        caliber = f"stripped via {os.path.basename(strip_tool)}"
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


def _synthetic_tree(tmp, size_bytes, waiver=None, machine=None):
    root = os.path.join(tmp, "root")
    build = os.path.join(tmp, "build")
    os.makedirs(os.path.join(root, "products", "iems"))
    os.makedirs(os.path.join(build, "products", "iems", "bin"))
    os.makedirs(os.path.join(root, "ci", "baseline"))
    with open(os.path.join(root, "products", "iems", "product.yaml"), "w") as handle:
        handle.write("product: iems\nbudgets:\n  rss_max_mib: 64\n  binary_max_kib: 4096\n")
    if size_bytes is not None:
        with open(os.path.join(build, "products", "iems", "bin", "iems"), "wb") as handle:
            if machine is None:
                handle.write(b"\0" * size_bytes)
            else:
                # Minimal ELF ident + e_machine header, zero-padded to size;
                # enough for strip-tool selection (fake strips do the rest).
                header = bytearray(64)
                header[0:4] = b"\x7fELF"
                header[4] = 2  # ELFCLASS64
                header[5] = 1  # ELFDATA2LSB
                header[6] = 1  # EV_CURRENT
                header[16:18] = (2).to_bytes(2, "little")       # ET_EXEC
                header[18:20] = machine.to_bytes(2, "little")   # e_machine
                handle.write(header)
                handle.write(b"\0" * (size_bytes - len(header)))
    if waiver is not None:
        with open(os.path.join(root, WAIVERS_REL), "w") as handle:
            json.dump({"waivers": [waiver]}, handle)
    return root, build


def _fake_strip(tmp, name="fake-strip", exit_code=0):
    """Executable strip stand-in: exit 0 leaves the size untouched."""
    bindir = os.path.join(tmp, "bin")
    os.makedirs(bindir, exist_ok=True)
    path = os.path.join(bindir, name)
    with open(path, "w") as handle:
        handle.write(f"#!/bin/sh\nexit {exit_code}\n")
    os.chmod(path, 0o755)
    return path


def selftest():
    kib = 1024
    waiver = {
        "product": "iems", "budget_kib": 4096, "observed_kib": 5841,
        "ceiling_kib": 6144, "target_kib": 4096, "expires": "2027-03-31",
        "reason": "synthetic", "exit_condition": "synthetic",
    }

    def bad_waiver(**changes):
        entry = dict(waiver)
        for key, value in changes.items():
            if value is None:
                entry.pop(key, None)
            else:
                entry[key] = value
        return entry

    # (name, size, waiver, today, expected rc, options)
    # options: machine (ELF e_machine), strip mode:
    #   "fake" explicit no-op strip, "fail" explicit failing strip,
    #   "missing" explicit nonexistent strip, "env" STRIP=<fake>,
    #   "auto" no explicit tool (PATH holds only the named fake tools)
    #   with "path_tools" listing which fake strip names exist in PATH.
    cases = [
        ("under budget passes", 3000 * kib, None, "2026-12-28", 0, {}),
        ("over budget without waiver fails", 5841 * kib, None, "2026-12-28", 1, {}),
        ("over budget with waiver warn-passes", 5841 * kib, waiver, "2026-12-28", 0, {}),
        ("past waiver ceiling fails", 7000 * kib, waiver, "2026-12-28", 1, {}),
        ("expired waiver fails", 5841 * kib, waiver, "2027-04-01", 1, {}),
        ("missing artifact fails", None, waiver, "2026-12-28", 1, {}),
        ("strip failure fails, no raw fallback", 3000 * kib, None,
         "2026-12-28", 1, {"strip": "fail"}),
        ("missing explicit strip fails", 3000 * kib, None,
         "2026-12-28", 1, {"strip": "missing"}),
        ("STRIP env var honored", 3000 * kib, None,
         "2026-12-28", 0, {"strip": "env"}),
        ("auto strip on non-ELF fails", 3000 * kib, None,
         "2026-12-28", 1, {"strip": "auto", "path_tools": ["strip"]}),
        ("auto aarch64 without cross strip fails", 3000 * kib, None,
         "2026-12-28", 1,
         {"strip": "auto", "machine": 183, "path_tools": ["strip"]}),
        ("auto aarch64 picks aarch64-linux-gnu-strip", 3000 * kib, None,
         "2026-12-28", 0,
         {"strip": "auto", "machine": 183,
          "path_tools": ["aarch64-linux-gnu-strip"]}),
        ("auto x86_64 picks strip", 3000 * kib, None,
         "2026-12-28", 0,
         {"strip": "auto", "machine": 62, "path_tools": ["strip"]}),
        ("waiver for unknown product fails schema", 3000 * kib,
         bad_waiver(product="nope"), "2026-12-28", 1, {}),
        ("waiver with non-ISO expires fails schema", 3000 * kib,
         bad_waiver(expires="2027/03/31"), "2026-12-28", 1, {}),
        ("waiver with impossible expires fails schema", 3000 * kib,
         bad_waiver(expires="2027-02-30"), "2026-12-28", 1, {}),
        ("waiver with zero ceiling fails schema", 3000 * kib,
         bad_waiver(ceiling_kib=0), "2026-12-28", 1, {}),
        ("waiver with string ceiling fails schema", 3000 * kib,
         bad_waiver(ceiling_kib="6144"), "2026-12-28", 1, {}),
        ("waiver missing reason fails schema", 3000 * kib,
         bad_waiver(reason=None), "2026-12-28", 1, {}),
    ]
    saved_env = {key: os.environ.get(key) for key in ("STRIP", "PATH")}
    failures = 0
    try:
        for name, size, wv, today, expected, options in cases:
            with tempfile.TemporaryDirectory() as tmp:
                root, build = _synthetic_tree(
                    tmp, size, wv, machine=options.get("machine"))
                mode = options.get("strip", "fake")
                os.environ.pop("STRIP", None)
                if saved_env["PATH"] is not None:
                    os.environ["PATH"] = saved_env["PATH"]
                strip_arg = None
                if mode == "fake":
                    strip_arg = _fake_strip(tmp)
                elif mode == "fail":
                    strip_arg = _fake_strip(tmp, exit_code=1)
                elif mode == "missing":
                    strip_arg = os.path.join(tmp, "no-such-strip")
                elif mode == "env":
                    os.environ["STRIP"] = _fake_strip(tmp)
                elif mode == "auto":
                    for tool in options.get("path_tools", []):
                        _fake_strip(tmp, name=tool)
                    os.environ["PATH"] = os.path.join(tmp, "bin")
                got = check(root, build,
                            today=datetime.date.fromisoformat(today),
                            strip=strip_arg)
            status = "ok" if got == expected else "MISMATCH"
            if got != expected:
                failures += 1
            print(f"  [{status}] selftest: {name} (rc={got}, expected {expected})")
    finally:
        for key, value in saved_env.items():
            if value is None:
                os.environ.pop(key, None)
            else:
                os.environ[key] = value
    if failures:
        print(f"❌ [PRODUCT_BUDGET] selftest {failures} case(s) mismatched")
        return 1
    print(f"✅ [PRODUCT_BUDGET] selftest passed ({len(cases)} cases).")
    return 0


def main():
    parser = argparse.ArgumentParser(description="Check product binary budgets.")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--build", default="build", help="build directory")
    parser.add_argument("--allow-missing", action="store_true",
                        help="partial local builds only; CI must not use this")
    parser.add_argument("--strip", default=None,
                        help="strip tool for the stripped-size caliber "
                             "(default: $STRIP, else chosen by ELF e_machine: "
                             "aarch64 -> aarch64-linux-gnu-strip, "
                             "x86_64 -> strip; failure fails the gate, "
                             "no raw-size fallback)")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    return check(os.path.abspath(args.root), os.path.abspath(args.build),
                 allow_missing=args.allow_missing, strip=args.strip)


if __name__ == "__main__":
    sys.exit(main())
