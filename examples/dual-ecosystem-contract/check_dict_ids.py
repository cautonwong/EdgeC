#!/usr/bin/env python3
"""方案 B: firmware-side dict ID existence check (CI gate).

modular-001 firmware aligns to semantic-dict IDs only; the dict
(catalog/semantic-dict/dict.json) is the object-semantics source
(中文名/单位/量程), point tables stay on hx + edge_point_mapping.
Every ID in fw_dict_ids.json must exist in the dict for its protocol;
a renamed/removed dict entry turns this red instead of silently
desynchronising firmware.

Usage: check_dict_ids.py [--root .] [--self-test]
"""
import argparse
import copy
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def check(root, manifest):
    with open(os.path.join(root, "catalog", "semantic-dict", "dict.json"),
              encoding="utf-8") as f:
        entries = json.load(f)["entries"]
    known = {(e["protocol"], e["id"]) for e in entries}
    errs = []
    seen = set()
    for item in manifest.get("ids") or []:
        key = (item.get("protocol"), item.get("id"))
        if key in seen:
            errs.append(f"duplicate fw dict id {key}")
        seen.add(key)
        if key not in known:
            errs.append(f"fw dict id not in semantic dict: {key}")
    if not seen:
        errs.append("fw_dict_ids.json declares no ids")
    return errs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.abspath(
        os.path.join(HERE, "..", "..")))
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()
    with open(os.path.join(HERE, "fw_dict_ids.json"), encoding="utf-8") as f:
        manifest = json.load(f)
    errs = check(args.root, manifest)
    if args.self_test:
        bad = copy.deepcopy(manifest)
        bad["ids"].append({"protocol": "DLT698.45", "id": "0xFFFF"})
        bad["ids"].append(dict(bad["ids"][0]))
        red = check(args.root, bad)
        print(f"self-test mutation detected {len(red)}: {red}")
        if len(red) < 2:
            return 1
    if errs:
        for e in errs:
            print(f"FAIL: {e}")
        return 1
    print(f"OK fw dict ids aligned: {len(manifest['ids'])} ids exist "
          "in semantic dict")
    return 0


if __name__ == "__main__":
    sys.exit(main())
