#!/usr/bin/env python3
"""Synthetic regression for the taiqu-algo package.

Generates the three seeded scenarios (gen_synthetic.py), runs the
taiqu-algo binary on each, and checks the report against
fixtures/baseline.json ranges plus the known injected-anomaly ground
truth.  Any drift outside a baseline range is a failure: update the
baseline only with a spec change (docs/evidence/TAIQU-001/spec.md).

Usage: regression.py --bin PATH [--baseline PATH] [--selftest]
--selftest proves the checker itself goes red on a tampered baseline.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_synthetic  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_BASELINE = os.path.join(HERE, "..", "fixtures", "baseline.json")


def run_scenario(binary, scenario, tmp):
    csv_path = os.path.join(tmp, f"{scenario}.csv")
    with open(csv_path, "w", encoding="utf-8") as handle:
        handle.write(gen_synthetic.generate(scenario))
    proc = subprocess.run([binary, csv_path], capture_output=True, text=True,
                          timeout=120)
    if proc.returncode != 0:
        raise RuntimeError(
            f"{scenario}: taiqu-algo rc={proc.returncode}: {proc.stderr.strip()}")
    report = {}
    anomalies = {}
    for line in proc.stdout.splitlines():
        if line.startswith("anomaly "):
            fields = dict(part.split("=", 1) for part in line.split()[1:])
            anomalies[int(fields["meter"])] = fields
        elif "=" in line:
            key, value = line.split("=", 1)
            report[key] = value
    return report, anomalies


def check(binary, baseline):
    """Return (errors, summaries); empty errors means green."""
    errors = []
    summaries = []
    with tempfile.TemporaryDirectory() as tmp:
        for scenario, expect in baseline["scenarios"].items():
            report, anomalies = run_scenario(binary, scenario, tmp)
            for key, want in expect.get("equals", {}).items():
                if report.get(key) != str(want):
                    errors.append(
                        f"{scenario}.{key}={report.get(key)!r} want {want!r}")
            for key, (lo, hi) in expect.get("ranges", {}).items():
                try:
                    value = int(report[key])
                except (KeyError, ValueError):
                    errors.append(f"{scenario}.{key} missing/not int: "
                                  f"{report.get(key)!r}")
                    continue
                if not lo <= value <= hi:
                    errors.append(
                        f"{scenario}.{key}={value} outside baseline [{lo},{hi}]")
            summaries.append(
                f"{scenario}: overall={report.get('overall_verdict')} "
                f"unbalance={report.get('unbalance_weighted_permille')}permille "
                f"loss_rate={report.get('loss_rate_permille')}permille "
                f"residual={report.get('residual_rate_permille')}permille "
                f"flagged={report.get('meters_flagged')}")
            if scenario == "loss_theft":
                for meter_id, flag in gen_synthetic.INJECTED.items():
                    row = anomalies.get(meter_id)
                    if row is None:
                        errors.append(f"loss_theft: injected meter {meter_id} "
                                      "not flagged")
                    elif int(row["flags"], 16) & flag != flag:
                        errors.append(
                            f"loss_theft: meter {meter_id} flags={row['flags']} "
                            f"missing injected bit 0x{flag:02x}")
    return errors, summaries


def selftest(binary, baseline):
    """Negative control: a tampered baseline must be rejected."""
    tampered = json.loads(json.dumps(baseline))
    tampered["scenarios"]["clean"]["ranges"]["loss_rate_permille"] = [900, 1000]
    errors, _ = check(binary, tampered)
    if not errors:
        print("❌ [TAIQU_REGRESSION] selftest: tampered baseline passed")
        return False
    print("selftest ok: tampered baseline rejected "
          f"({errors[0]})")
    return True


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", required=True, help="path to taiqu-algo binary")
    parser.add_argument("--baseline", default=DEFAULT_BASELINE)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args(argv)
    with open(args.baseline, encoding="utf-8") as handle:
        baseline = json.load(handle)
    if args.selftest:
        return 0 if selftest(args.bin, baseline) else 1
    errors, summaries = check(args.bin, baseline)
    for line in summaries:
        print(f"  {line}")
    if errors:
        for error in errors:
            print(f"❌ [TAIQU_REGRESSION] {error}")
        return 1
    print("✅ [TAIQU_REGRESSION] 3 synthetic scenarios within baseline; "
          "6/6 injected anomaly meters flagged with expected bits")
    return 0


if __name__ == "__main__":
    sys.exit(main())
