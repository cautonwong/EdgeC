#!/usr/bin/env python3
"""Deterministic synthetic taiqu （台区） load curves with known injections.

Three scenarios, 7 days x 96 intervals (15 min), 60 user meters:

  clean       balanced phases, 3% technical loss only, no anomaly
  unbalanced  phase A scaled 1.45x, phase C 0.70x (known heavy phase A)
  loss_theft  3% technical + 8% unmetered loss, plus one meter each of
              drop / zero / stuck / spike / night-heavy / reverse

The same seed always produces byte-identical CSV, so regression results
are reproducible.  This proves detection of known injections and the
fixed-point numeric口径； it makes no claim about real台区 data.

Usage: gen_synthetic.py SCENARIO OUT.csv
"""

import random
import sys

INTERVALS = 672  # 7 days * 96
METERS = 60
SEED = 20261230

# Daily shape by hour (relative load), double-peak residential台区.
SHAPE = [
    0.25, 0.20, 0.18, 0.18, 0.22, 0.35, 0.70, 0.95,
    0.85, 0.65, 0.60, 0.65, 0.75, 0.65, 0.60, 0.65,
    0.80, 1.10, 1.50, 1.65, 1.45, 1.10, 0.70, 0.40,
]

# Injected anomaly meters in loss_theft: meter_id -> flag bit.
INJECTED = {
    1007: 0x02,  # DROP
    1012: 0x01,  # ZERO
    1020: 0x10,  # STUCK
    1033: 0x04,  # SPIKE
    1041: 0x08,  # NIGHT
    1048: 0x20,  # REVERSE
}


def _meter_series(scenario):
    rng = random.Random(SEED)
    # Identical scale ladder per phase so clean phases balance by construction.
    ladder = [220 + 35 * i for i in range(20)]
    series = []
    for m in range(METERS):
        phase = m // 20
        scale = ladder[m % 20]
        if scenario == "unbalanced":
            scale = int(scale * (1.45 if phase == 0 else 0.70 if phase == 2 else 1.0))
        wh = []
        for t in range(INTERVALS):
            shape = SHAPE[(t // 4) % 24]
            noise = 1.0 + rng.uniform(-0.03, 0.03)
            wh.append(max(1, round(scale * shape * noise)))
        series.append([1000 + m, phase, 1, wh])

    if scenario == "loss_theft":
        by_id = {row[0]: row for row in series}
        drop = by_id[1007][3]
        for t in range(INTERVALS // 2, INTERVALS):
            drop[t] = round(drop[t] * 0.25)
        by_id[1012][3] = [0] * INTERVALS
        by_id[1020][3] = [300] * INTERVALS
        by_id[1033][3][400] = 20000
        night = by_id[1041][3]
        for t in range(INTERVALS):
            night[t] = 800 if (t // 4) % 24 < 5 else 20
        reverse = by_id[1048][3]
        for t in range(0, INTERVALS, 10):
            reverse[t] = -200
    return series


def generate(scenario):
    """Return CSV text for one scenario."""
    if scenario not in ("clean", "unbalanced", "loss_theft"):
        raise ValueError(f"unknown scenario {scenario!r}")
    series = _meter_series(scenario)
    # loss rate: clean/unbalanced 3% technical; loss_theft 3% + 8% unmetered.
    keep = 0.89 if scenario == "loss_theft" else 0.97
    lines = [f"# taiqu-csv v1 scenario={scenario} seed={SEED}"]
    for t in range(INTERVALS):
        phase_wh = [0, 0, 0]
        for _mid, phase, _active, wh in series:
            phase_wh[phase] += wh[t]
        user_sum = sum(phase_wh)
        supply = round(user_sum / keep)
        # Phase current from phase energy share of supply: I = P/(U*pf),
        # P = wh*4 (15-min interval), U=220 V, pf=0.95.
        currents = []
        for p in range(3):
            phase_supply = supply * phase_wh[p] / user_sum if user_sum else 0
            currents.append(round(phase_supply * 4 * 1000 / (220 * 0.95)))
        lines.append(
            f"interval,{t},{currents[0]},{currents[1]},{currents[2]},"
            f"{supply},{user_sum},1")
    for meter_id, phase, active, wh in series:
        lines.append(
            f"meter,{meter_id},{phase},{active}," + ",".join(str(v) for v in wh))
    return "\n".join(lines) + "\n"


def main(argv):
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    with open(argv[2], "w", encoding="utf-8") as handle:
        handle.write(generate(argv[1]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
