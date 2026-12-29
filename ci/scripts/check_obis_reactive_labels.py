#!/usr/bin/env python3
"""Guard: DLMS reactive-energy OBIS labels must follow Blue Book Table 65.

C=3 is +R (QI+QII), C=4 is -R (QIII+QIV), C=5 is QI, C=6 is QII,
C=7 is QIII, C=8 is QIV.
Labelling C=3..6 as Q1..Q4 was a real mislabel (fixed 2026-12-29 in
catalog/semantic-dict, scripts/parse_full_pdf_schemas.py and
scripts/build_exhaustive_idls.py); this guard keeps it from returning
in any scripts/*.py OBIS tuple ("1.0.<C>.8.<E>.255", NAME, DESC).
"""
import argparse
import os
import re
import sys

# C value -> regex the NAME+DESC must match (case-insensitive).
EXPECTED = {
    3: r"(\+R|QI\s*\+\s*QII|PLUS|组合无功\s*1)",
    4: r"(-R|QIII\s*\+\s*QIV|MINUS|组合无功\s*2)",
    5: r"\bQI\b|Q1\b|第一象限|一象限",
    6: r"\bQII\b|Q2\b|第二象限|二象限",
    7: r"\bQIII\b|Q3\b|第三象限|三象限",
    8: r"\bQIV\b|Q4\b|第四象限|四象限",
}
TUPLE_RE = re.compile(
    r'\(\s*"1\.0\.(\d+)\.8\.\d+\.255"\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)'
)


def problems_in_text(text, where):
    problems = []
    for m in TUPLE_RE.finditer(text):
        c = int(m.group(1))
        if c not in EXPECTED:
            continue
        label = m.group(2) + " " + m.group(3)
        if not re.search(EXPECTED[c], label, re.IGNORECASE):
            problems.append(
                f"{where}: 1.0.{c}.8.* labelled {label!r} does not match "
                f"Blue Book Table 65 (C=3:+R QI+QII, C=4:-R QIII+QIV, "
                f"C=5:QI, C=6:QII)"
            )
    return problems


def selftest():
    good = (
        '("1.0.3.8.0.255", "OBIS_REACTIVE_ENERGY_PLUS_TOTAL", "Reactive Energy +R (QI+QII) Total")\n'
        '("1.0.4.8.0.255", "OBIS_REACTIVE_ENERGY_MINUS_TOTAL", "Reactive Energy -R (QIII+QIV) Total")\n'
        '("1.0.5.8.0.255", "OBIS_REACTIVE_ENERGY_QI_TOTAL", "Reactive Energy QI Total")\n'
        '("1.0.6.8.0.255", "OBIS_REACTIVE_ENERGY_QII_TOTAL", "Reactive Energy QII Total")\n'
        '("1.0.7.8.0.255", "OBIS_REACTIVE_ENERGY_QIII_TOTAL", "Reactive Energy QIII Total")\n'
        '("1.0.8.8.0.255", "OBIS_REACTIVE_ENERGY_QIV_TOTAL", "Reactive Energy QIV Total")\n'
    )
    bad = (
        '("1.0.3.8.0.255", "OBIS_REACTIVE_ENERGY_Q1_TOTAL", "Reactive Energy Q1 Total")\n'
        '("1.0.5.8.0.255", "OBIS_REACTIVE_ENERGY_Q3_TOTAL", "Reactive Energy Q3 Total")\n'
        '("1.0.7.8.0.255", "OBIS_REACTIVE_ENERGY_Q1_TOTAL", "Reactive Energy Q1 Total")\n'
        '("1.0.8.8.0.255", "OBIS_REACTIVE_ENERGY_Q2_TOTAL", "Reactive Energy Q2 Total")\n'
    )
    if problems_in_text(good, "good"):
        print("SELFTEST FAIL: good fixture flagged")
        return 1
    if len(problems_in_text(bad, "bad")) != 4:
        print("SELFTEST FAIL: bad fixture not fully flagged")
        return 1
    print("check_obis_reactive_labels selftest OK")
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.abspath(
        os.path.join(os.path.dirname(__file__), "..", "..")))
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    problems = []
    scripts_dir = os.path.join(args.root, "scripts")
    for name in sorted(os.listdir(scripts_dir)):
        if name.endswith(".py"):
            path = os.path.join(scripts_dir, name)
            with open(path, encoding="utf-8", errors="replace") as f:
                problems += problems_in_text(f.read(), f"scripts/{name}")
    for p in problems:
        print("OBIS_REACTIVE_LABEL_VIOLATION:", p)
    if problems:
        return 1
    print("check_obis_reactive_labels OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
