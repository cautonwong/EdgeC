#!/usr/bin/env python3
"""Executable ELF symbol isolation guard for the DCU and IEMS products.

Runs `nm` on the built product binaries and fails when the link pulled in a
non-domain or cross-product symbol. The selftest fixtures stand in a synthetic
`<binary>.nm` table for the binary, so the guard stays hermetic without
committing ELF files.
"""

import argparse
import os
import subprocess
import sys

PRODUCTS = ("dcu", "iems", "ftu", "dtu")
# The unified FTU/DTU binaries must not pull the App Platform or either
# industrial product's symbols (W3-01 invariant).
UNIFIED_TERMINAL_PREFIXES = (
    "dcu_698_",
    "dcu_node_",
    "iems_node_",
    "iems_app_",
    "iwasm_",
    "wasm_mgr_",
    "wasm_scheduler_",
    "app_host_",
)
FORBIDDEN = (
    "ecg_",
    "dicom_",
    "ccsds_",
    "hl7_fhir_",
    "rehab_",
    "smartbox_",
    "wasm_mgr_",
    "wasm_scheduler_",
)
CROSS_PRODUCT = {
    "iems": ("dcu_698_", "dcu_node_"),
    "dcu": ("iems_node_", "iems_app_"),
    "ftu": UNIFIED_TERMINAL_PREFIXES,
    "dtu": UNIFIED_TERMINAL_PREFIXES,
}
PREFIX = "PRODUCT_SYMBOL_ISOLATION"


def binary_path(build, product):
    name = f"edge-{product}" if product in ("ftu", "dtu") else product
    return os.path.join(build, "products", product, "bin", name)


def nm_output(path):
    """Return symbol-table lines for the product, or the fixture `.nm` file."""
    fixture = path + ".nm"
    if os.path.isfile(fixture):
        with open(fixture, "r", encoding="utf-8") as handle:
            return handle.read().splitlines()
    if not os.path.isfile(path):
        raise FileNotFoundError(f"missing product binary: {path}")
    with open(path, "rb") as handle:
        if handle.read(4) != b"\x7fELF":
            raise RuntimeError(f"not an ELF binary: {path}")
    proc = subprocess.run(
        ["nm", path], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
    )
    if proc.returncode != 0:
        raise RuntimeError(f"nm failed on {path}: {proc.stderr.strip()}")
    return proc.stdout.splitlines()


def symbol_name(line):
    """Extract the symbol name from one nm line (defined or undefined)."""
    parts = line.split()
    if len(parts) >= 3:
        return parts[2].split("@", 1)[0]
    if len(parts) == 2:
        return parts[1].split("@", 1)[0]
    return None


def scan(build):
    scanned = []
    violations = []
    for product in PRODUCTS:
        path = binary_path(build, product)
        lines = nm_output(path)
        names = [name for name in (symbol_name(line) for line in lines) if name]
        scanned.append(f"{os.path.relpath(path, build)} ({len(names)} symbols)")
        for name in names:
            for prefix in FORBIDDEN:
                if name.startswith(prefix):
                    violations.append(
                        f"{product}: forbidden non-domain symbol {name} ({prefix}*)"
                    )
            for prefix in CROSS_PRODUCT[product]:
                if name.startswith(prefix):
                    violations.append(
                        f"{product}: cross-product symbol {name} ({prefix}*)"
                    )
    return scanned, violations


def main():
    parser = argparse.ArgumentParser(
        description="Check built product binaries for leaked symbols."
    )
    parser.add_argument("--build", default="build", help="build directory")
    args = parser.parse_args()
    build = os.path.abspath(args.build)

    try:
        scanned, violations = scan(build)
    except (FileNotFoundError, RuntimeError) as error:
        print(f"❌ [{PREFIX}] {error}")
        return 1

    if violations:
        print(f"❌ [{PREFIX}] {len(violations)} forbidden symbol(s):")
        for violation in violations:
            print(f"   - {violation}")
        return 1

    print(f"✅ [{PREFIX}] scanned {', '.join(scanned)}; 0 forbidden symbols.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
