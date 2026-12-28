#!/usr/bin/env python3
"""Collect short cyclictest latency evidence as structured JSON.

Honesty rules (docs/rt/RT_CHECKLIST.md):
- If cyclictest is not installed, report status "tool_missing" with an
  install hint and NO latency numbers. Nothing is fabricated.
- If cyclictest runs but fails (e.g. no permission for mlockall or RT
  priority), report status "run_failed" with its stderr, again with no
  invented numbers.
- A short run is evidence grade E2 only; it does not qualify a target
  for hard-RT claims (that needs E3 soak under load / E4 on target HW).

Usage:
    python3 tools/rt/cyclictest_evidence.py [--duration 5]
        [--interval-us 1000] [--priority 80] [--no-mlock]
        [--out FILE] [--require]

Exit codes: 0 when evidence (including an honest tool_missing report)
was produced; 3 with --require unless status is "ok".
"""
import argparse
import json
import re
import shutil
import subprocess
import sys

# cyclictest summary line, e.g.:
# T: 0 ( 1234) P:80 I:1000 C:  5000 Min: 2 Act: 5 Avg: 4 Max: 31
SUMMARY_RE = re.compile(
    r"T:\s*(?P<thread>\d+)\s*\(\s*(?P<pid>\d+)\)\s*P:(?P<priority>\d+)"
    r"\s*I:(?P<interval_us>\d+)\s*C:\s*(?P<cycles>\d+)"
    r"\s*Min:\s*(?P<min_us>\d+)\s*Act:\s*(?P<act_us>\d+)"
    r"\s*Avg:\s*(?P<avg_us>\d+)\s*Max:\s*(?P<max_us>\d+)")


def collect(duration_s, interval_us, priority, mlock):
    report = {
        "schema": "edgec.cyclictest_evidence/v1",
        "evidence_grade": "E2-short-run",
        "tool": "cyclictest",
        "requested": {
            "duration_s": duration_s,
            "interval_us": interval_us,
            "priority": priority,
            "mlockall": mlock,
        },
    }
    path = shutil.which("cyclictest")
    if path is None:
        report.update({
            "status": "tool_missing",
            "latency_us": None,
            "detail": "cyclictest not found on PATH; no latency data "
                      "collected and none fabricated",
            "install_hint": "install rt-tests (Debian/Ubuntu: "
                            "apt install rt-tests) on the target, "
                            "then re-run",
        })
        return report
    report["tool_path"] = path
    cmd = [path, "-q", f"-p{priority}", f"-i{interval_us}",
           f"-D{duration_s}s"]
    if mlock:
        cmd.insert(1, "-m")
    report["command"] = cmd
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True,
                              timeout=duration_s + 30)
    except (OSError, subprocess.TimeoutExpired) as exc:
        report.update({"status": "run_failed", "latency_us": None,
                       "detail": f"cyclictest did not complete: {exc}"})
        return report
    report["returncode"] = proc.returncode
    threads = []
    for match in SUMMARY_RE.finditer(proc.stdout):
        threads.append({k: int(v) for k, v in match.groupdict().items()})
    if proc.returncode != 0 or not threads:
        report.update({
            "status": "run_failed",
            "latency_us": None,
            "detail": "cyclictest exited non-zero or produced no "
                      "summary line; no latency numbers reported",
            "stderr_tail": proc.stderr.strip().splitlines()[-5:],
            "hint": "RT priority/mlockall usually need root or "
                    "CAP_SYS_NICE+CAP_IPC_LOCK; retry with "
                    "--no-mlock and a lower --priority to separate "
                    "permission failures from latency results",
        })
        return report
    report.update({
        "status": "ok",
        "threads": threads,
        "latency_us": {
            "min": min(t["min_us"] for t in threads),
            "avg_max": max(t["avg_us"] for t in threads),
            "max": max(t["max_us"] for t in threads),
        },
        "detail": "short run only (E2); not a hard-RT qualification",
    })
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--duration", type=int, default=5,
                        help="run length in seconds (default 5)")
    parser.add_argument("--interval-us", type=int, default=1000)
    parser.add_argument("--priority", type=int, default=80)
    parser.add_argument("--no-mlock", action="store_true")
    parser.add_argument("--out", help="also write JSON to this file")
    parser.add_argument("--require", action="store_true",
                        help="exit 3 unless status is ok")
    args = parser.parse_args()
    report = collect(args.duration, args.interval_us, args.priority,
                     mlock=not args.no_mlock)
    text = json.dumps(report, indent=2, ensure_ascii=False)
    print(text)
    if args.out:
        with open(args.out, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    if args.require and report["status"] != "ok":
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
