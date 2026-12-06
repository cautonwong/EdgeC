#!/usr/bin/env python3
"""Keep OpenSSL behind the crypto port.

The port is foundation/hal_crypto.h; infra/crypto implements it and is the one
place allowed to include <openssl/*>. Any direct OpenSSL user in the other
non-target layers fails the guard. The composition roots under targets/ must
register the production backend; a missing registration is reported as a
warning because the adapter is a separate task.
"""

import argparse
import glob
import os
import re
import sys

from c_source_scan import NON_TARGET_LAYERS, iter_layer_files, require_nonempty

OPENSSL = re.compile(r'#\s*include\s*[<"]openssl/')
# The port implementation lives one layer down from the consumer-owned contract.
PORT_IMPL_PREFIX = "infra/crypto/"
DEBT = {}


def scan(root):
    sources = require_nonempty(
        "CRYPTO_BOUNDARY", iter_layer_files(root, NON_TARGET_LAYERS)
    )
    direct = {}
    for rel, path in sources:
        if rel.startswith(PORT_IMPL_PREFIX):
            continue
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            if OPENSSL.search(handle.read()):
                direct[rel] = True
    registered = False
    for path in glob.glob(os.path.join(root, "targets", "**", "*.c"), recursive=True):
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
            # The composition root registers the adapter, whose implementation
            # calls hal_crypto_register() one layer down.
            if "hal_crypto_register(" in text or "edge_crypto_openssl_register(" in text:
                registered = True
                break
    return sorted(direct), registered


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    direct, registered = scan(root)

    errors = [rel for rel in direct if rel not in DEBT]
    if errors:
        print("[CRYPTO_BOUNDARY] new direct OpenSSL users outside the port:")
        for rel in errors:
            print(f"  {rel}")
        return 1

    stale = [
        rel
        for rel in DEBT
        if rel not in direct and os.path.exists(os.path.join(root, rel))
    ]
    if stale:
        print(f"[CRYPTO_BOUNDARY] warning: {len(stale)} debt entr(ies) no longer include OpenSSL")
        for rel in stale:
            print(f"  {rel}")
    if not registered:
        print("[CRYPTO_BOUNDARY] warning: no production hal_crypto_register() call in targets/")
    print(f"[CRYPTO_BOUNDARY] clean: {len(direct)} known direct user(s), "
          f"{len(DEBT) - len(stale)} debt item(s) pinned.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
