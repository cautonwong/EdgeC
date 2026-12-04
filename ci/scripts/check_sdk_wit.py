#!/usr/bin/env python3
"""Fail when sdk/c/edge_app_sdk.h differs from tools/gen_app_sdk.py output.

The guard regenerates the header in memory from sdk/wit/app.v1.wit and
compares every byte with the committed file. A manual edit, a stale hash or a
WIT change that was not regenerated all turn this guard red.
"""

import argparse
import importlib.util
import os
import sys

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
GENERATOR_PATH = os.path.join(REPO_ROOT, "tools", "gen_app_sdk.py")
WIT_PATH = os.path.join("sdk", "wit", "app.v1.wit")
HEADER_PATH = os.path.join("sdk", "c", "edge_app_sdk.h")


def _load_generator():
    spec = importlib.util.spec_from_file_location("edgec_gen_app_sdk", GENERATOR_PATH)
    if spec is None or spec.loader is None:
        raise SystemExit(f"check_sdk_wit: cannot load {GENERATOR_PATH}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=REPO_ROOT)
    root = os.path.abspath(parser.parse_args().root)
    wit_path = os.path.join(root, WIT_PATH)
    header_path = os.path.join(root, HEADER_PATH)
    try:
        with open(wit_path, "r", encoding="utf-8") as handle:
            wit_text = handle.read()
        with open(header_path, "rb") as handle:
            committed = handle.read()
    except OSError as exc:
        print(f"check_sdk_wit: {exc}")
        return 1

    generator = _load_generator()
    try:
        rendered = generator.render(wit_text).encode("utf-8")
    except ValueError as exc:
        print(f"check_sdk_wit: generator rejected the WIT: {exc}")
        return 1
    if committed != rendered:
        # Locate the first differing byte to make the failure actionable.
        limit = min(len(committed), len(rendered))
        offset = next((i for i in range(limit) if committed[i] != rendered[i]), limit)
        print("check_sdk_wit: sdk/c/edge_app_sdk.h is not the WIT-derived bytes")
        print(f"  first difference at byte {offset}")
        print(f"  committed length {len(committed)}, expected {len(rendered)}")
        print("  run: python3 tools/gen_app_sdk.py --root .")
        return 1
    print(f"check_sdk_wit: ok ({len(rendered)} bytes, sha256 {generator.hashlib.sha256(rendered).hexdigest()[:16]}...)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
