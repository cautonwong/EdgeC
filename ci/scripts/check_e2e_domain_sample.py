#!/usr/bin/env python3
"""Southbound -> mapping -> northbound domain sample gate.

Live mode proves, on every CI run, that
examples/e2e-domain-sample/e2e_domain_sample.py really closes the loop
(loopback simulators only, explicitly not real hardware / broker):

  1. the hx edge_point_mapping table validates with the real hx
     binary when one is provided (EDGEC_REQUIRE_HX=1 fails closed,
     mirroring check_hx_ci.py; check_hx_ci.py remains the full hx
     gate, this only pins the sample's mapping source);
  2. Modbus TCP + DL/T 698.45 simulated meters, unified through the
     hx mapping scales and the semantic-dictionary scales/units,
     publish value/quality/source_ts over MQTT and answer a 698
     master-station GET with the same engineering values;
  3. a degraded southbound cycle propagates quality="bad" (MQTT
     value=null, 698 northbound DAR) instead of a stale good value.

--selftest is the negative control: tampering the hx mapping scale,
the dictionary unit or the dictionary scale must each turn the
sample red, so the gate cannot pass on a drifted mapping source.

Usage: python3 ci/scripts/check_e2e_domain_sample.py [--root .]
           [--selftest]
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

SAMPLE = "examples/e2e-domain-sample/e2e_domain_sample.py"
MAPPING = "targets/iems/mappings/iems_modbus_mapping.yaml"
DICTIONARY = "catalog/semantic-dict/dict.json"
NOW_MS = 1720000000000
# Independent expectations (the sample's simulated truth), duplicated
# here on purpose: the gate must not trust the sample's own constants.
EXPECTED = {
    "VOLTAGE_PHASE_A": (220.5, "V", "电压"),
    "GRID_POWER": (12345.0, "W", "有功功率"),
    "GRID_FREQUENCY": (49.98, "Hz", "电网频率"),
}


def run_sample(root, extra=()):
    cmd = [sys.executable, os.path.join(root, SAMPLE),
           "--root", root, "--now-ms", str(NOW_MS)] + list(extra)
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    return proc


def parse_evidence(proc):
    for line in proc.stdout.splitlines():
        if line.startswith("E2E_EVIDENCE "):
            return json.loads(line[len("E2E_EVIDENCE "):])
    raise AssertionError(
        f"no E2E_EVIDENCE line (rc={proc.returncode}):\n"
        f"{proc.stdout}\n{proc.stderr}")


def check_evidence(evidence):
    assert evidence["loopback_only"] is True, evidence
    assert evidence["source_ts"] == NOW_MS, evidence
    bindings = {b["name"]: b for b in evidence["bindings"]}
    assert set(bindings) == set(EXPECTED), bindings
    for name, (_value, unit, name_zh) in EXPECTED.items():
        assert bindings[name]["unit"] == unit, bindings[name]
        assert bindings[name]["name_zh"] == name_zh, bindings[name]
    good = evidence["cycles"]["good"]
    points = {p["name"]: p for p in good["mqtt_points"]}
    for name, (value, unit, _zh) in EXPECTED.items():
        point = points[name]
        assert abs(point["value"] - value) < 1e-9, point
        assert point["quality"] == "good", point
        assert point["source_ts"] == NOW_MS, point
        assert point["unit"] == unit, point
        assert abs(good["dlt698_master"][name] - value) < 1e-9, good
        sample = good["samples"][name]
        assert sample["quality"] == "good", sample
        # Both southbound protocols contributed a raw reading.
        assert set(sample["sources"]) == {"modbus", "dlt698"}, sample
    degraded = evidence["cycles"]["degraded"]
    points = {p["name"]: p for p in degraded["mqtt_points"]}
    voltage = points["VOLTAGE_PHASE_A"]
    assert voltage["value"] is None and voltage["quality"] == "bad", voltage
    assert voltage["source_ts"] == NOW_MS + 1000, voltage
    master = degraded["dlt698_master"]["VOLTAGE_PHASE_A"]
    assert master == {"value": None, "dar": 2}, master
    for name in ("GRID_POWER", "GRID_FREQUENCY"):
        assert points[name]["quality"] == "good", points[name]
        assert abs(points[name]["value"] - EXPECTED[name][0]) < 1e-9


def find_hx(root):
    cand = os.environ.get("EDGEC_HX")
    if cand and os.access(cand, os.X_OK):
        return cand
    if os.environ.get("EDGEC_REQUIRE_HX") == "1":
        return None  # no silent fallback to a stale binary (CI pins hx)
    local = os.path.join(root, ".local", "linux-x86_64", "bin", "hx")
    if os.access(local, os.X_OK):
        return local
    return shutil.which("hx")


def check_hx_mapping(root):
    hx = find_hx(root)
    if not hx:
        if os.environ.get("EDGEC_REQUIRE_HX") == "1":
            print("ERROR: EDGEC_REQUIRE_HX=1 but hx missing; "
                  "failing closed", file=sys.stderr)
            return False
        print("WARNING: hx not found; sample mapping not hx-validated "
              "in this run", file=sys.stderr)
        return True
    proc = subprocess.run(
        [hx, "schema", "validate", os.path.join(root, MAPPING)],
        capture_output=True, text=True, timeout=120)
    if proc.returncode != 0:
        print(f"hx schema validate failed:\n{proc.stdout}{proc.stderr}",
              file=sys.stderr)
        return False
    print(f"  ok hx schema validate {MAPPING} ({hx})")
    return True


def selftest(root):
    """Negative controls: drifted mapping sources must go red."""
    with tempfile.TemporaryDirectory() as tmp:
        mapping_text = open(os.path.join(root, MAPPING),
                            encoding="utf-8").read()
        assert "scale: 0.1" in mapping_text
        bad_mapping = os.path.join(tmp, "mapping.yaml")
        with open(bad_mapping, "w", encoding="utf-8") as handle:
            handle.write(mapping_text.replace("scale: 0.1",
                                              "scale: 0.2", 1))
        proc = run_sample(root, ["--mapping", bad_mapping])
        assert proc.returncode != 0, \
            "tampered hx mapping scale must fail the sample"
        print("  ok negative: tampered hx mapping scale rejected")

        dictionary = json.load(open(os.path.join(root, DICTIONARY),
                                    encoding="utf-8"))
        for label, mutate in (
                ("unit", lambda e: e.update(unit="kV")),
                ("scale_exp", lambda e: e.update(scale_exp=0))):
            doc = json.loads(json.dumps(dictionary))
            for entry in doc["entries"]:
                if entry["protocol"] == "DLT698.45" and \
                        entry["id"] == "0x2000":
                    mutate(entry)
            bad_dict = os.path.join(tmp, f"dict-{label}.json")
            with open(bad_dict, "w", encoding="utf-8") as handle:
                json.dump(doc, handle)
            proc = run_sample(root, ["--dict", bad_dict])
            assert proc.returncode != 0, \
                f"tampered dictionary {label} must fail the sample"
            print(f"  ok negative: tampered dictionary {label} rejected")

        proc = run_sample(root, ["--mapping",
                                 os.path.join(tmp, "missing.yaml")])
        assert proc.returncode != 0, "missing mapping must fail closed"
        print("  ok negative: missing mapping rejected")
    print("check_e2e_domain_sample selftest: mapping/dictionary drift "
          "and missing source are rejected")
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    if args.selftest:
        return 0 if selftest(root) else 1
    if not check_hx_mapping(root):
        return 1
    proc = run_sample(root)
    if proc.returncode != 0:
        print(f"❌ [E2E_DOMAIN] sample failed rc={proc.returncode}")
        print(proc.stdout)
        print(proc.stderr, file=sys.stderr)
        return 1
    try:
        check_evidence(parse_evidence(proc))
    except AssertionError as exc:
        print(f"❌ [E2E_DOMAIN] evidence mismatch: {exc}")
        return 1
    print("✅ [E2E_DOMAIN] Modbus+698 southbound -> hx mapping / semantic "
          "dict -> MQTT + 698 master northbound asserted "
          "(value/quality/source_ts, degraded DAR; loopback only)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
