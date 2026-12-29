#!/usr/bin/env python3
"""Smoke run for the vpp-demo seed.

The demo main program builds with the main project; this smoke executes
the seed's reusable configuration logic: it loads extension.yaml and
vpp_config.json, cross-checks tags/overrides/params, and runs one
dispatch decision (charge limit + SoC reserve) with assertions.
Run by catalog/check_catalog.py (python-run).
"""

import json
import os
import sys

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    with open(os.path.join(HERE, "extension.yaml"), encoding="utf-8") as f:
        ext = yaml.safe_load(f)
    with open(os.path.join(HERE, "vpp_config.json"), encoding="utf-8") as f:
        cfg = json.load(f)

    assert ext["product"] == "EdgeOS_VPP_Demo", ext
    enabled = ext["enabled_tags"]
    assert len(enabled) == len(set(enabled)) and enabled, enabled
    for tag in ext.get("overrides", {}):
        assert tag in enabled, f"override {tag} not in enabled_tags"
    for include in ext.get("includes", []):
        path = os.path.join(HERE, "..", "..", include)
        assert os.path.exists(path), f"include missing: {include}"

    tags = cfg["tags"]
    ids = [t["id"] for t in tags]
    assert len(ids) == len(set(ids)), ids
    params = {p["key"]: p["val"] for p in cfg["params"]}
    assert params["max_charge_limit"] > 0
    assert 0 < params["min_soc_reserve"] < 100

    # One dispatch decision: SoC below reserve -> charge at the limit;
    # SoC healthy -> no forced charge.
    def dispatch(soc_percent):
        if soc_percent < params["min_soc_reserve"]:
            return params["max_charge_limit"]
        return 0.0

    assert dispatch(10.0) == 5000.0
    assert dispatch(80.0) == 0.0
    print(f"vpp-demo smoke PASS tags={len(tags)} "
          f"charge_limit={params['max_charge_limit']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
