#!/usr/bin/env python3
"""Measure old/shadow/new switch and rollback time with a stubbed service.

The controller is ``tools/migration/switch/run_switch.py``. This tool stages a
copy of the capability manifest in /tmp, injects synthetic zero-diff parity
reports (the bench is not a parity run), switches, gates, kills and verifies,
and records UTC start/complete timestamps and durations.

The "service apply" step is a stub: it reads the generated launch config and
sleeps ``--stub-ms``. That models a service reload but does not start or stop
any real process. The report is therefore stubbed RTO evidence, not field RTO.

Usage:
  python3 bench_rto.py --stub-ms 2000 --out /tmp/rto-run
  python3 bench_rto.py --selftest
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timezone
from pathlib import Path

SCHEMA = "iems-rto-report/v1"
RUN_SWITCH = Path(__file__).resolve().parent.parent / "switch" / "run_switch.py"
DEFAULT_MANIFEST = Path(__file__).resolve().parent.parent / "switch" / "capabilities.json"


class BenchError(Exception):
    """Cannot stage or run the bench (exit 3)."""


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _load_json(path: Path) -> dict:
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except OSError as exc:
        raise BenchError(f"cannot read {path}: {exc}") from exc
    except ValueError as exc:
        raise BenchError(f"{path}: invalid JSON: {exc}") from exc
    if not isinstance(doc, dict):
        raise BenchError(f"{path}: top level must be an object")
    return doc


def _write_json(path: Path, doc: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def prepare_workspace(manifest_path: Path, work_dir: Path) -> tuple[Path, Path, Path, Path]:
    manifest = _load_json(manifest_path)
    capabilities = manifest.get("capabilities")
    if not isinstance(capabilities, list) or not capabilities:
        raise BenchError(f"{manifest_path}: capabilities must be a non-empty array")
    today = datetime.now(timezone.utc).strftime("%Y-%m-%d")
    for cap in capabilities:
        if not isinstance(cap, dict) or not cap.get("id"):
            raise BenchError(f"{manifest_path}: every capability needs an id")
        cap["state"] = "old"
        # Stub bench only: the controller refuses rows without evidence. Mark
        # those rows synthetic so the drill can run; never copy this back.
        if not cap.get("evidence"):
            cap["evidence"] = ["bench-synthetic-stub"]
        cap["last_parity"] = {
            "shadow_diff": 0,
            "report": "bench-synthetic-zero",
            "sha256": "synthetic",
            "date": today,
        }
    work_dir.mkdir(parents=True, exist_ok=True)
    staged_manifest = work_dir / "capabilities.json"
    _write_json(staged_manifest, manifest)
    old_dir = work_dir / "releases" / "old"
    new_dir = work_dir / "releases" / "new"
    for side, path in (("old", old_dir), ("new", new_dir)):
        path.mkdir(parents=True, exist_ok=True)
        (path / "RELEASE").write_text(f"{side} release (bench stub)\n", encoding="utf-8")
    return staged_manifest, old_dir, new_dir, work_dir / "switch-audit.jsonl"


def _apply_stub(launch_path: Path, expected_mode: str, stub_ms: int) -> dict:
    launch = _load_json(launch_path)
    mode = launch.get("mode")
    if mode != expected_mode:
        raise BenchError(f"launch mode {mode!r} != expected {expected_mode!r}")
    delay = max(stub_ms, 0) / 1000.0
    time.sleep(delay)
    return {"kind": "simulated service reload", "launch_mode": mode, "delay_s": delay}


def run_step(label: str, base: list[str], args: list[str], launch_path: Path,
             expected_mode: str | None, stub_ms: int, timeout: float) -> dict:
    start_utc = utc_now()
    started = time.monotonic()
    entry = {
        "step": label,
        "start_utc": start_utc,
        "command": ["run_switch.py", *args],
        "exit_code": None,
        "controller_s": None,
        "stub_s": 0.0,
        "rto_s": None,
        "stub": None,
        "result": None,
        "stdout_tail": "",
        "stderr_tail": "",
    }
    try:
        proc = subprocess.run(
            [sys.executable, str(RUN_SWITCH), *base, *args],
            capture_output=True, text=True, timeout=timeout, check=False,
        )
        controller_s = time.monotonic() - started
        entry["exit_code"] = proc.returncode
        entry["controller_s"] = round(controller_s, 3)
        entry["stdout_tail"] = proc.stdout[-2000:]
        entry["stderr_tail"] = proc.stderr[-2000:]
        try:
            entry["result"] = json.loads(proc.stdout)
        except ValueError:
            entry["result"] = None
        if proc.returncode == 0 and expected_mode is not None:
            stub_started = time.monotonic()
            entry["stub"] = _apply_stub(launch_path, expected_mode, stub_ms)
            entry["stub_s"] = round(time.monotonic() - stub_started, 3)
    except subprocess.TimeoutExpired:
        entry["stderr_tail"] = f"timeout after {timeout}s"
    except BenchError as exc:
        entry["stderr_tail"] = str(exc)
    entry["complete_utc"] = utc_now()
    if entry["controller_s"] is not None:
        entry["rto_s"] = round(entry["controller_s"] + entry["stub_s"], 3)
    return entry


def run_bench(manifest_path: Path, work_dir: Path, stub_ms: int = 0,
              timeout: float = 120.0) -> dict:
    if work_dir.exists() and any(work_dir.iterdir()):
        raise BenchError(f"{work_dir} is not empty; use a fresh --out directory")
    staged, old_dir, new_dir, audit = prepare_workspace(manifest_path, work_dir)
    synthetic_evidence = sum(
        1 for cap in _load_json(staged)["capabilities"]
        if "bench-synthetic-stub" in cap.get("evidence", [])
    )
    launch = work_dir / "launch.json"
    base = ["--manifest", str(staged), "--audit", str(audit),
            "--launch-config", str(launch), "--old-dir", str(old_dir),
            "--new-dir", str(new_dir)]
    started = utc_now()
    steps = [
        run_step("switch-to-shadow", base, ["switch", "--to", "shadow"], launch,
                 "shadow", stub_ms, timeout),
        run_step("switch-to-new", base, ["switch", "--to", "new"], launch,
                 "new", stub_ms, timeout),
        run_step("gate", base, ["gate"], launch, None, stub_ms, timeout),
        run_step("rollback-kill", base, ["kill"], launch, "old", stub_ms, timeout),
        run_step("verify-audit", base, ["verify"], launch, None, stub_ms, timeout),
    ]
    gate = next((step["result"] for step in steps if step["step"] == "gate"), None)
    verify = next((step["result"] for step in steps if step["step"] == "verify-audit"), None)
    ok = all(step["exit_code"] == 0 for step in steps)
    report = {
        "schema": SCHEMA,
        "claim": "stubbed RTO only; not field RTO and not Verified",
        "measured": "run_switch.py controller time plus simulated service reload",
        "stub_ms": stub_ms,
        "synthetic_evidence_injected": synthetic_evidence,
        "manifest": str(Path(manifest_path).resolve()),
        "work_dir": str(work_dir.resolve()),
        "audit": str(audit.resolve()),
        "started_utc": started,
        "finished_utc": utc_now(),
        "steps": steps,
        "rto_s": {step["step"]: step["rto_s"] for step in steps},
        "gate": gate,
        "audit_verify": verify,
        "ok": ok,
    }
    _write_json(work_dir / "rto-report.json", report)
    return report


def _summary(report: dict) -> str:
    lines = [
        f"RTO report: {'PASS' if report['ok'] else 'FAIL'} "
        f"(stub only, not field RTO)",
        f"work_dir: {report['work_dir']}",
        f"stub_ms: {report['stub_ms']}",
        "step                      exit  controller_s  stub_s  rto_s",
    ]
    for step in report["steps"]:
        lines.append(
            f"{step['step']:<24} {str(step['exit_code']):>4}  "
            f"{str(step['controller_s']):>12}  {step['stub_s']:>6}  {step['rto_s']:>6}"
        )
    return "\n".join(lines)


# --------------------------------------------------------------------------
# selftest
# --------------------------------------------------------------------------

def run_selftest() -> int:
    checks: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str = "") -> None:
        checks.append((name, ok, detail))

    dep = subprocess.run([sys.executable, str(RUN_SWITCH), "selftest"],
                         capture_output=True, text=True, timeout=120, check=False)
    check("run_switch selftest dependency", dep.returncode == 0)
    check("run_switch selftest ok", '"ok": true' in dep.stdout.lower())

    with tempfile.TemporaryDirectory(prefix="iems-rto-selftest-") as tmp:
        report = run_bench(DEFAULT_MANIFEST, Path(tmp), stub_ms=20)
        check("bench ok", report["ok"], json.dumps(report["rto_s"]))
        check("five steps", len(report["steps"]) == 5)
        check("gate PASS", (report["gate"] or {}).get("status") == "PASS")
        check("audit chain ok", (report["audit_verify"] or {}).get("ok") is True)
        check("stub applied", all(step["stub_s"] >= 0.02 for step in report["steps"]
                                  if step["stub"] is not None and step["exit_code"] == 0))
        check("start/complete timestamps",
              all(step["start_utc"] and step["complete_utc"] for step in report["steps"]))
        check("RTO non-negative",
              all(value is not None and value >= 0 for value in report["rto_s"].values()))
        check("report file written",
              (Path(tmp) / "rto-report.json").is_file())
        manifest = _load_json(Path(tmp) / "capabilities.json")
        check("rollback leaves all old",
              all(cap["state"] == "old" for cap in manifest["capabilities"]))
        check("synthetic evidence is reported",
              isinstance(report.get("synthetic_evidence_injected"), int))
        audit_lines = (Path(tmp) / "switch-audit.jsonl").read_text().splitlines()
        check("audit has three transitions", len(audit_lines) == 3, str(len(audit_lines)))
        check("report is strict JSON",
              bool(json.dumps(report, allow_nan=False)))

    with tempfile.TemporaryDirectory(prefix="iems-rto-selftest-bad-") as tmp:
        bad_manifest = _load_json(DEFAULT_MANIFEST)
        bad_manifest["schema"] = "not-a-manifest-schema"
        bad_path = Path(tmp) / "bad.json"
        _write_json(bad_path, bad_manifest)
        report = run_bench(bad_path, Path(tmp) / "work", stub_ms=0)
        check("bad manifest fails", report["ok"] is False)
        check("bad manifest nonzero exit", report["steps"][0]["exit_code"] == 2,
              str(report["steps"][0]["exit_code"]))

    try:
        run_bench(Path("/tmp/definitely-absent-manifest.json"),
                  Path(tempfile.mkdtemp(prefix="iems-rto-missing-")), stub_ms=0)
        check("missing manifest raises", False)
    except BenchError:
        check("missing manifest raises", True)

    stale = Path(tempfile.mkdtemp(prefix="iems-rto-stale-"))
    (stale / "old-file").write_text("stale", encoding="utf-8")
    try:
        run_bench(DEFAULT_MANIFEST, stale, stub_ms=0)
        check("non-empty work dir refused", False)
    except BenchError:
        check("non-empty work dir refused", True)
    shutil.rmtree(stale, ignore_errors=True)

    passed = sum(1 for _, ok, _ in checks if ok)
    for name, ok, detail in checks:
        suffix = f" ({detail})" if detail and not ok else ""
        print(f"{'PASS' if ok else 'FAIL'} {name}{suffix}")
    print(f"selftest {passed}/{len(checks)} ok")
    return 0 if passed == len(checks) else 1


class Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        self.print_usage(sys.stderr)
        print(f"FAIL {message}", file=sys.stderr)
        raise SystemExit(3)


def build_parser() -> argparse.ArgumentParser:
    parser = Parser(description="Stubbed old/shadow/new RTO bench")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--out", type=Path, help="work directory (default: /tmp)")
    parser.add_argument("--stub-ms", type=int, default=0,
                        help="simulated service reload time per transition")
    parser.add_argument("--timeout", type=float, default=120.0)
    parser.add_argument("--selftest", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.selftest:
        if args.out or args.stub_ms or args.manifest != DEFAULT_MANIFEST:
            print("FAIL --selftest takes no other mode", file=sys.stderr)
            return 3
        return run_selftest()
    work_dir = args.out or Path(tempfile.mkdtemp(prefix="iems-rto-", dir="/tmp"))
    try:
        report = run_bench(args.manifest, work_dir, args.stub_ms, args.timeout)
    except BenchError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 3
    print(_summary(report))
    print(f"report: {work_dir / 'rto-report.json'}")
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
