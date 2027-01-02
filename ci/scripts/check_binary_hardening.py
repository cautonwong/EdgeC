#!/usr/bin/env python3
"""check_binary_hardening.py - W1-04 Release ELF hardening gate.

Every production ELF must be PIE, have a non-executable stack, Full RELRO and
a stack canary. The check reads the built artifact with
`readelf -h -lW -d -s`; it never trusts compiler flags or a configure log.

Usage:
    check_binary_hardening.py --build <build-dir>
    check_binary_hardening.py --selftest

--selftest compiles one hardened and one deliberately weak ELF in a temp dir
so the gate cannot silently pass everything.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

PRODUCTS = ("dcu", "iems", "app-host", "edgeos-launcher", "edgeos-launcher-helper", "ftu", "dtu", "edge-gateway")


def _binary_name(product):
    # The unified FTU/DTU composition root keeps the product-facing edge-<p> name.
    return f"edge-{product}" if product in ("ftu", "dtu") else product
PREFIX = "[BINARY_HARDENING]"


def _run(cmd):
    return subprocess.run(cmd, text=True, capture_output=True)


def find_binaries(build):
    """Return {product: path}. Prefer cmd/<product>/ layout, then any match."""
    found = {}
    search_roots = [build, os.path.join(build, "products")]
    for product in PRODUCTS:
        name = _binary_name(product)
        candidates = [
            os.path.join(build, "cmd", product, name),
            os.path.join(build, "products", product, "bin", name),
        ]
        candidates += [
            os.path.join(root, name)
            for root in search_roots
            if os.path.isfile(os.path.join(root, name))
        ]
        path = next((p for p in candidates if os.path.isfile(p)), None)
        if path is None:
            for dirpath, dirnames, filenames in os.walk(build):
                if name in filenames:
                    path = os.path.join(dirpath, name)
                    break
        if path is not None:
            found[product] = os.path.abspath(path)
    return found


def check_elf(path):
    """Return a list of missing hardening properties for one ELF."""
    failures = []
    proc = _run(["readelf", "-h", "-lW", "-d", "-s", path])
    if proc.returncode != 0:
        return [f"readelf failed: {proc.stderr.strip()}"]
    text = proc.stdout

    header_type = re.search(r"^\s*Type:\s+(\S+)", text, re.MULTILINE)
    if not header_type or header_type.group(1) != "DYN":
        failures.append("not PIE (ELF type is not DYN)")

    if not re.search(r"^\s*GNU_RELRO\b", text, re.MULTILINE):
        failures.append("missing GNU_RELRO program header")
    if not re.search(r"\b(?:BIND_NOW|DF_BIND_NOW|DF_1_NOW)\b", text):
        failures.append("missing BIND_NOW (not Full RELRO)")

    stack = re.search(
        r"^\s*GNU_STACK\s+\S+\s+\S+\s+\S+\s+\S+\s+\S+\s+(\S+)\s+\S+",
        text,
        re.MULTILINE,
    )
    if not stack:
        failures.append("missing GNU_STACK program header")
    elif stack.group(1) != "RW":
        failures.append(f"GNU_STACK flags are {stack.group(1)}, expected RW (no E)")

    if "__stack_chk_fail" not in text:
        failures.append("__stack_chk_fail not referenced (stack protector absent)")
    return failures


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", help="build directory with product executables")
    parser.add_argument("--selftest", action="store_true", help="compile good/bad fixtures")
    args = parser.parse_args()

    if args.selftest:
        return selftest()
    if not args.build:
        parser.error("--build or --selftest is required")

    build = os.path.abspath(args.build)
    binaries = find_binaries(build)
    missing = [p for p in PRODUCTS if p not in binaries]
    if missing:
        print(f"{PREFIX} missing built binaries: {', '.join(missing)}")
        return 1

    rc = 0
    for product in PRODUCTS:
        path = binaries[product]
        failures = check_elf(path)
        if failures:
            rc = 1
            print(f"{PREFIX} FAIL {product}: {path}")
            for failure in failures:
                print(f"  - {failure}")
        else:
            print(f"{PREFIX} PASS {product}: PIE + Full RELRO + NX stack + canary")
    return rc


FIXTURE_SOURCE = r"""
#include <stdio.h>
#include <string.h>
volatile int edge_fixture_sink;
int edge_fixture_copy(const char *src) {
    char buf[64];
    memcpy(buf, src, sizeof(buf));
    edge_fixture_sink++;
    return buf[0] + buf[63];
}
int main(void) {
    char src[64] = {0};
    printf("%d\n", edge_fixture_copy(src));
    return 0;
}
"""

GOOD_FLAGS = [
    "-O2",
    "-fPIE",
    "-pie",
    "-fstack-protector-strong",
    "-D_FORTIFY_SOURCE=2",
    "-Wl,-z,relro,-z,now",
    "-Wl,-z,noexecstack",
]
BAD_FLAGS = ["-O0", "-fno-stack-protector", "-no-pie", "-Wl,-z,execstack", "-Wl,-z,lazy"]


def selftest():
    cc = shutil.which("cc") or shutil.which("gcc")
    readelf = shutil.which("readelf")
    if not cc or not readelf:
        print(f"{PREFIX} SKIP selftest: cc/readelf unavailable")
        return 0
    with tempfile.TemporaryDirectory(prefix="edgec-harden-") as tmp:
        source = os.path.join(tmp, "fixture.c")
        with open(source, "w", encoding="utf-8") as handle:
            handle.write(FIXTURE_SOURCE)
        good = os.path.join(tmp, "good")
        bad = os.path.join(tmp, "bad")
        for out, flags in ((good, GOOD_FLAGS), (bad, BAD_FLAGS)):
            proc = _run([cc, source, "-o", out] + flags)
            if proc.returncode != 0:
                print(f"{PREFIX} FAIL selftest compile: {proc.stderr.strip()}")
                return 1

        good_failures = check_elf(good)
        if good_failures:
            print(f"{PREFIX} FAIL selftest: hardened fixture rejected: {good_failures}")
            return 1

        bad_failures = check_elf(bad)
        expected = [
            "not PIE",
            "missing BIND_NOW",
            "GNU_STACK flags are RWE",
            "__stack_chk_fail",
        ]
        missing = [
            marker for marker in expected
            if not any(marker in failure for failure in bad_failures)
        ]
        if missing:
            print(f"{PREFIX} FAIL selftest: weak fixture not rejected for {missing}; "
                  f"got {bad_failures}")
            return 1
        print(f"{PREFIX} selftest PASS: hardened fixture accepted; weak fixture rejected "
              f"({len(bad_failures)} findings)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
