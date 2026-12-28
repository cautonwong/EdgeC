#!/usr/bin/env python3
"""nd-style secondary-development front-end.

    tools/nd.py new target  <name> [--out <dir>]
    tools/nd.py new profile <name> --device bms|pcs|meter [--product iems]
                                   [--unit-id N] [--base-addr N] [--out <dir>]
    tools/nd.py new domain|protocol|device-map|eapp <name> [--out <dir>]
    tools/nd.py --selftest

Thin wrapper over tools/scaffold.py (the templates and guards live there);
this only gives the two high-frequency paths the `new <kind>` shape.
A new target builds unmodified:

    python3 tools/nd.py new target scaffold_demo
    cmake -S . -B build-scaffold_demo -DEDGEC_PRODUCT=scaffold_demo
    cmake --build build-scaffold_demo --target edge-scaffold_demo

A new vendor profile is zero-C configuration; validate + generate its table:

    python3 tools/nd.py new profile acme_bms --device bms
    .local/linux-x86_64/bin/hx schema validate \\
        targets/iems/mappings/profiles/acme_bms.yaml
"""

import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
KINDS = ("target", "profile", "domain", "protocol", "device-map", "eapp")


def main(argv):
    if argv and argv[0] == "--selftest":
        argv = ["--selftest"]
    elif len(argv) >= 2 and argv[0] == "new" and argv[1] in KINDS:
        argv = argv[1:]
    else:
        print(__doc__, file=sys.stderr)
        return 2
    scaffold = os.path.join(HERE, "scaffold.py")
    return subprocess.run([sys.executable, scaffold, *argv]).returncode


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
