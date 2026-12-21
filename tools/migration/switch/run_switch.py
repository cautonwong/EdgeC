#!/usr/bin/env python3
"""G5 switchover controller for IEMS v3 -> EdgeC.

Reads the capability manifest (owner/state/evidence/last_parity), enforces the
old -> shadow -> new state machine and the G5 gate (coverage 100%, shadow diff
0), writes the launch config that selects each side, and appends hash-chained
lines to switch-audit.jsonl. `verify` checks that chain line by line. `kill` is
the one-command rollback to old.

This tool sends no control commands and starts no services. Shadow is only a
launch-config mode: every shadow capability gets authority=old and
new_write_enable=false, so the new side may observe but not execute. `selftest`
stages releases in /tmp, simulates both services from the launch config, and
proves the rollback drill has zero double-writes and a complete audit trail.
"""
from __future__ import annotations

import argparse
import contextlib
import fcntl
import hashlib
import io
import json
import os
import shlex
import shutil
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

CAPABILITY_SCHEMA = "iems-g5-capabilities/v1"
LAUNCH_SCHEMA = "iems-g5-launch/v1"
STATES = ("old", "shadow", "new")
# Forward transitions only; rollback entries may move any state back to old.
ALLOWED = {"old": {"old", "shadow"}, "shadow": {"shadow", "new"}, "new": {"new"}}
AUDIT_FIELDS = (
    "time",
    "capability",
    "transition",
    "coverage",
    "gate",
    "rollback",
    "rollback_cmd",
    "states_after",
)
# First link of the audit hash chain; every line's prev_hash points at the
# previous line's hash, so an edited, reordered or deleted line breaks it.
CHAIN_GENESIS = "0" * 64

DEFAULT_OLD_DIR = "/srv/iems/old"
DEFAULT_NEW_DIR = "/srv/iems/new"


class SwitchError(Exception):
    """Bad input, corrupt audit, or manifest/audit drift (exit 2)."""


class PolicyError(SwitchError):
    """A switch the manifest/gate does not allow (exit 1)."""


def _now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _today() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%d")


def _read_json(path: Path) -> dict:
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except OSError as exc:
        raise SwitchError(f"cannot read {path}: {exc}") from exc
    except ValueError as exc:
        raise SwitchError(f"{path}: invalid JSON: {exc}") from exc
    if not isinstance(doc, dict):
        raise SwitchError(f"{path}: top level must be an object")
    return doc


def _write_json_atomic(path: Path, doc: dict) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as handle:
            json.dump(doc, handle, ensure_ascii=False, indent=2)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp, path)
    except BaseException:
        with contextlib.suppress(OSError):
            os.unlink(tmp)
        raise


def _sha256(path: Path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def load_manifest(path: Path) -> dict:
    doc = _read_json(path)
    if doc.get("schema") != CAPABILITY_SCHEMA:
        raise SwitchError(f"{path}: schema must be {CAPABILITY_SCHEMA!r}")
    capabilities = doc.get("capabilities")
    if not isinstance(capabilities, list) or not capabilities:
        raise SwitchError(f"{path}: capabilities must be a non-empty list")
    seen = set()
    for cap in capabilities:
        if not isinstance(cap, dict):
            raise SwitchError(f"{path}: capability entry must be an object")
        cid = cap.get("id")
        if not isinstance(cid, str) or not cid:
            raise SwitchError(f"{path}: capability id must be a non-empty string")
        if cid in seen:
            raise SwitchError(f"{path}: duplicate capability id {cid!r}")
        seen.add(cid)
        if cap.get("state") not in STATES:
            raise SwitchError(f"{path}: {cid}: state must be one of {STATES}")
        if not isinstance(cap.get("owner"), str) or not cap["owner"]:
            raise SwitchError(f"{path}: {cid}: owner must be a non-empty string")
        evidence = cap.get("evidence")
        if not isinstance(evidence, list) or not all(
            isinstance(item, str) and item for item in evidence
        ):
            raise SwitchError(f"{path}: {cid}: evidence must be a list of paths")
        last_parity = cap.get("last_parity")
        if last_parity is not None:
            if not isinstance(last_parity, dict):
                raise SwitchError(f"{path}: {cid}: last_parity must be an object or null")
            diff = last_parity.get("shadow_diff")
            if not isinstance(diff, int) or isinstance(diff, bool) or diff < 0:
                raise SwitchError(
                    f"{path}: {cid}: last_parity.shadow_diff must be a non-negative integer"
                )
    return doc


def _states(manifest: dict) -> dict:
    return {cap["id"]: cap["state"] for cap in manifest["capabilities"]}


def _coverage(states: dict) -> dict:
    total = len(states)
    new = sum(1 for state in states.values() if state == "new")
    pct = round(100.0 * new / total, 2) if total else 0.0
    return {"new": new, "total": total, "pct": pct}


def _gate(manifest: dict) -> dict:
    reasons = []
    diffs = []
    capabilities = manifest["capabilities"]
    new = sum(1 for cap in capabilities if cap["state"] == "new")
    if new != len(capabilities):
        reasons.append(f"coverage {new}/{len(capabilities)} < 100%")
    for cap in capabilities:
        if not cap.get("evidence"):
            reasons.append(f"{cap['id']}: missing evidence")
        last_parity = cap.get("last_parity")
        diff = last_parity.get("shadow_diff") if isinstance(last_parity, dict) else None
        if diff is None:
            reasons.append(f"{cap['id']}: no parity result")
        elif diff != 0:
            reasons.append(f"{cap['id']}: shadow diff {diff}")
        else:
            diffs.append(diff)
    return {
        "status": "OPEN" if reasons else "PASS",
        "coverage": _coverage(_states(manifest)),
        "shadow_diff_max": max(diffs) if diffs else None,
        "reasons": reasons,
    }


def load_audit(path: Path) -> list:
    path = Path(path)
    if not path.exists():
        return []
    entries = []
    try:
        lines = path.read_text(encoding="utf-8").splitlines()
    except OSError as exc:
        raise SwitchError(f"cannot read {path}: {exc}") from exc
    for lineno, line in enumerate(lines, 1):
        if not line.strip():
            continue
        try:
            entry = json.loads(line)
        except ValueError as exc:
            raise SwitchError(f"{path}:{lineno}: invalid JSON: {exc}") from exc
        if not isinstance(entry, dict):
            raise SwitchError(f"{path}:{lineno}: entry must be an object")
        entries.append(entry)
    return entries


def validate_audit(entries: list, capability_ids: list) -> None:
    ids = set(capability_ids)
    previous = None
    for lineno, entry in enumerate(entries, 1):
        for field in AUDIT_FIELDS:
            if field not in entry:
                raise SwitchError(f"audit line {lineno}: missing {field!r}")
        coverage = entry["coverage"]
        if not isinstance(coverage, dict):
            raise SwitchError(f"audit line {lineno}: coverage must be an object")
        states = entry["states_after"]
        if not isinstance(states, dict) or set(states) != ids:
            raise SwitchError(f"audit line {lineno}: states_after must cover every capability")
        if any(state not in STATES for state in states.values()):
            raise SwitchError(f"audit line {lineno}: invalid state in states_after")
        new = sum(1 for state in states.values() if state == "new")
        if coverage.get("total") != len(ids) or coverage.get("new") != new:
            raise SwitchError(f"audit line {lineno}: coverage does not match states_after")
        if not isinstance(entry["rollback"], bool):
            raise SwitchError(f"audit line {lineno}: rollback must be a boolean")
        if not isinstance(entry["rollback_cmd"], str) or not entry["rollback_cmd"]:
            raise SwitchError(f"audit line {lineno}: rollback_cmd must be a command string")
        if previous is not None:
            for cid, after in states.items():
                before = previous["states_after"].get(cid)
                if entry["rollback"]:
                    if after != "old":
                        raise SwitchError(
                            f"audit line {lineno}: rollback left {cid} in {after!r}"
                        )
                elif after not in ALLOWED.get(before, set()):
                    raise SwitchError(
                        f"audit line {lineno}: {cid} {before!r}->{after!r} is not forward"
                    )
            if not entry["rollback"] and new < previous["coverage"].get("new", 0):
                raise SwitchError(f"audit line {lineno}: coverage regressed without rollback")
        previous = entry


def audit_hash(entry: dict) -> str:
    """Canonical sha256 of an audit entry, excluding the `hash` field itself."""
    body = {key: value for key, value in entry.items() if key != "hash"}
    canonical = json.dumps(body, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
    return hashlib.sha256(canonical.encode("utf-8")).hexdigest()


def verify_audit_chain(entries: list) -> dict:
    """Check prev_hash/hash on every line and report the first break.

    Lines written before the chain existed have no hash; they are reported as
    legacy version 0 (not tamper-evident) instead of crashing. A file where
    some lines are chained and another line has the fields stripped is not
    legacy; it is a tampered chain.
    """
    chained = any("hash" in entry or "prev_hash" in entry for entry in entries)
    previous = CHAIN_GENESIS
    for lineno, entry in enumerate(entries, 1):
        if "hash" not in entry or "prev_hash" not in entry:
            if chained:
                return {
                    "ok": False,
                    "legacy": False,
                    "line": lineno,
                    "error": (
                        f"audit line {lineno}: chained audit is missing hash/prev_hash "
                        "(tampered)"
                    ),
                }
            return {
                "ok": False,
                "legacy": True,
                "line": lineno,
                "error": (
                    f"audit line {lineno}: version 0 (pre-hash-chain) line without "
                    "hash/prev_hash; no tamper evidence available"
                ),
            }
        if entry["prev_hash"] != previous:
            return {
                "ok": False,
                "legacy": False,
                "line": lineno,
                "error": (
                    f"audit line {lineno}: prev_hash does not match the previous "
                    f"line hash {previous}"
                ),
            }
        expected = audit_hash(entry)
        if entry["hash"] != expected:
            return {
                "ok": False,
                "legacy": False,
                "line": lineno,
                "error": f"audit line {lineno}: content hash mismatch",
            }
        previous = entry["hash"]
    return {
        "ok": True,
        "legacy": False,
        "line": None,
        "error": None,
        "lines": len(entries),
        "head": previous,
    }


def _audit_tail_hash(path: Path) -> str:
    """Hash of the last audit line, or the genesis link for a new/legacy file."""
    path = Path(path)
    if not path.exists():
        return CHAIN_GENESIS
    last = ""
    try:
        with open(path, encoding="utf-8") as handle:
            for line in handle:
                if line.strip():
                    last = line
    except OSError as exc:
        raise SwitchError(f"cannot read {path}: {exc}") from exc
    if not last:
        return CHAIN_GENESIS
    try:
        entry = json.loads(last)
    except ValueError as exc:
        raise SwitchError(f"{path}: invalid JSON in last audit line: {exc}") from exc
    if not isinstance(entry, dict):
        raise SwitchError(f"{path}: last audit line must be an object")
    return entry.get("hash") or CHAIN_GENESIS


def _check_manifest_matches_audit(entries: list, states: dict) -> None:
    if entries and entries[-1]["states_after"] != states:
        raise SwitchError(
            "manifest state drifted from switch-audit; refusing to switch until the "
            "audited state is restored (hand edits without an audit line are not allowed)"
        )


def _append_audit(path: Path, entry: dict, allow_broken_tail: bool = False) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    try:
        entry["prev_hash"] = _audit_tail_hash(path)
    except SwitchError:
        if not allow_broken_tail:
            raise
        entry["prev_hash"] = CHAIN_GENESIS
    entry["hash"] = audit_hash(entry)
    needs_newline = False
    if path.exists() and path.stat().st_size > 0:
        with open(path, "rb") as tail_handle:
            tail_handle.seek(-1, os.SEEK_END)
            needs_newline = tail_handle.read(1) != b"\n"
    with open(path, "a", encoding="utf-8") as handle:
        if needs_newline:
            handle.write("\n")
        handle.write(json.dumps(entry, ensure_ascii=False, sort_keys=True) + "\n")
        handle.flush()
        os.fsync(handle.fileno())


def _launch_path(args) -> Path:
    if args.launch_config:
        return Path(args.launch_config)
    return Path(args.audit).resolve().parent / "launch.json"


@contextlib.contextmanager
def _state_lock(args):
    if getattr(args, "dry_run", False):
        yield
        return
    lock_path = Path(f"{args.audit}.lock")
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with open(lock_path, "a+", encoding="utf-8") as handle:
        fcntl.flock(handle.fileno(), fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


def build_launch(manifest: dict, old_dir: str, new_dir: str) -> dict:
    capabilities = {}
    for cap in manifest["capabilities"]:
        state = cap["state"]
        capabilities[cap["id"]] = {
            "state": state,
            "authority": "new" if state == "new" else "old",
            "old_write_enable": state in ("old", "shadow"),
            "new_write_enable": state == "new",
            "new_read_only": state == "shadow",
        }
    states = _states(manifest)
    old_enabled = any(state in ("old", "shadow") for state in states.values())
    new_enabled = any(state in ("shadow", "new") for state in states.values())
    if all(state == "new" for state in states.values()):
        mode = "new"
    elif all(state == "old" for state in states.values()):
        mode = "old"
    elif any(state == "shadow" for state in states.values()):
        mode = "shadow"
    else:
        mode = "mixed"
    return {
        "schema": LAUNCH_SCHEMA,
        "generated_at": _now(),
        "mode": mode,
        "services": {
            "old": {"enabled": old_enabled, "release_dir": str(old_dir)},
            "new": {"enabled": new_enabled, "release_dir": str(new_dir)},
        },
        "capabilities": capabilities,
    }


def _rollback_command(args) -> str:
    parts = [
        "python3",
        str(Path(__file__).resolve()),
        "--manifest",
        os.path.abspath(args.manifest),
        "--audit",
        os.path.abspath(args.audit),
        "--launch-config",
        os.path.abspath(_launch_path(args)),
        "--old-dir",
        args.old_dir,
        "--new-dir",
        args.new_dir,
        "kill",
    ]
    return " ".join(shlex.quote(part) for part in parts)


def _load_context(args):
    manifest = load_manifest(args.manifest)
    entries = load_audit(args.audit)
    chain = verify_audit_chain(entries)
    # Legacy version 0 audits stay readable; a broken chained audit is refused.
    if not chain["ok"] and not chain["legacy"]:
        raise SwitchError(f"switch-audit hash chain broken: {chain['error']}")
    validate_audit(entries, [cap["id"] for cap in manifest["capabilities"]])
    _check_manifest_matches_audit(entries, _states(manifest))
    return manifest, entries


def _select_targets(manifest: dict, to: str, requested: list) -> list:
    by_id = {cap["id"]: cap for cap in manifest["capabilities"]}
    if requested:
        unknown = [cid for cid in requested if cid not in by_id]
        if unknown:
            raise SwitchError(f"unknown capability: {', '.join(unknown)}")
        if len(set(requested)) != len(requested):
            raise SwitchError("duplicate --capability")
        targets = [by_id[cid] for cid in requested]
    else:
        source = "old" if to == "shadow" else "shadow"
        targets = [cap for cap in manifest["capabilities"] if cap["state"] == source]
    if not targets:
        raise SwitchError(f"no capabilities to switch to {to}")
    for cap in targets:
        expected = "old" if to == "shadow" else "shadow"
        if cap["state"] != expected:
            raise PolicyError(
                f"{cap['id']}: {cap['state']}->{to} is not allowed; only {expected}->{to}"
            )
        if not cap.get("evidence"):
            raise PolicyError(f"{cap['id']}: no evidence; refusing to switch")
    return targets


def _parity_diff(report: dict) -> int:
    if "ok" in report:
        if report["ok"] is not True:
            raise PolicyError("parity report is not ok")
        counts = [report.get(key, 0) for key in ("missing", "extra", "mismatches")]
        if any(not isinstance(count, int) or isinstance(count, bool) or count < 0 for count in counts):
            raise SwitchError("parity report counts must be non-negative integers")
        return sum(counts)
    diff = report.get("shadow_diff")
    if isinstance(diff, int) and not isinstance(diff, bool) and diff >= 0:
        return diff
    raise SwitchError("parity report has neither ok/counts nor shadow_diff")


def _require_parity(args, targets: list) -> None:
    if args.parity_report:
        if len(targets) != 1:
            raise SwitchError("--parity-report requires exactly one --capability")
        report_path = Path(args.parity_report)
        diff = _parity_diff(_read_json(report_path))
        if diff != 0:
            raise PolicyError(f"{targets[0]['id']}: shadow diff {diff} != 0")
        targets[0]["last_parity"] = {
            "shadow_diff": 0,
            "report": str(report_path),
            "sha256": _sha256(report_path),
            "date": _today(),
        }
        return
    bad = []
    for cap in targets:
        last_parity = cap.get("last_parity")
        diff = last_parity.get("shadow_diff") if isinstance(last_parity, dict) else None
        if diff != 0:
            bad.append(f"{cap['id']}: shadow_diff={diff}")
    if bad:
        raise PolicyError(
            "refusing new without a zero shadow diff (pass --parity-report): " + "; ".join(bad)
        )


def _transition(before: dict, targets: list, to: str) -> str:
    sources = {before[cap["id"]] for cap in targets}
    source = sources.pop() if len(sources) == 1 else "mixed"
    return f"{source}->{to}"


def _audit_entry(args, before: dict, manifest: dict, targets: list, to: str, rollback: bool) -> dict:
    states = _states(manifest)
    gate = _gate(manifest)
    ids = [cap["id"] for cap in targets]
    return {
        "time": _now(),
        "capability": ids[0] if len(ids) == 1 else "ALL",
        "transition": _transition(before, targets, to) if not rollback else _transition(before, targets, "old"),
        "coverage": _coverage(states),
        "gate": gate["status"],
        "gate_reasons": gate["reasons"],
        "shadow_diff_max": gate["shadow_diff_max"],
        "rollback": rollback,
        "rollback_cmd": _rollback_command(args),
        "states_after": states,
    }


def cmd_status(args) -> int:
    manifest, _ = _load_context(args)
    doc = {
        "manifest": str(Path(args.manifest).resolve()),
        "coverage": _coverage(_states(manifest)),
        "gate": _gate(manifest),
        "capabilities": [
            {
                "id": cap["id"],
                "owner": cap["owner"],
                "state": cap["state"],
                "shadow_diff": (cap.get("last_parity") or {}).get("shadow_diff"),
            }
            for cap in manifest["capabilities"]
        ],
    }
    print(json.dumps(doc, ensure_ascii=False, indent=2))
    return 0


def cmd_switch(args) -> int:
    with _state_lock(args):
        manifest, _ = _load_context(args)
        to = args.to
        if to == "old":
            raise PolicyError("switch --to old is the kill switch; run `run_switch.py ... kill`")
        if args.parity_report and to != "new":
            raise SwitchError("--parity-report is only valid with --to new")
        targets = _select_targets(manifest, to, args.capability)
        if to == "new":
            _require_parity(args, targets)
        before = _states(manifest)
        for cap in targets:
            cap["state"] = to
        entry = _audit_entry(args, before, manifest, targets, to, rollback=False)
        launch = build_launch(manifest, args.old_dir, args.new_dir)
        if not args.dry_run:
            _write_json_atomic(Path(args.manifest), manifest)
            _write_json_atomic(_launch_path(args), launch)
            _append_audit(Path(args.audit), entry)
        summary = {
            "ok": True,
            "dry_run": bool(args.dry_run),
            "manifest": str(Path(args.manifest).resolve()),
            "audit": str(Path(args.audit).resolve()),
            "launch_config": str(_launch_path(args).resolve()),
            "transition": entry["transition"],
            "coverage": entry["coverage"],
            "gate": entry["gate"],
            "capabilities": [cap["id"] for cap in targets],
        }
        print(json.dumps(summary, ensure_ascii=False, indent=2))
        return 0


def cmd_kill(args) -> int:
    with _state_lock(args):
        # The kill switch must converge to old even after a crash left the
        # manifest drifted or the audit hash chain broken. Only kill gets this
        # recovery path; switch/status/gate still fail closed via _load_context.
        manifest = load_manifest(args.manifest)
        before = _states(manifest)
        targets = [cap for cap in manifest["capabilities"] if cap["state"] != "old"]
        if not targets:
            targets = list(manifest["capabilities"])
        for cap in manifest["capabilities"]:
            cap["state"] = "old"
        entry = _audit_entry(args, before, manifest, targets, "old", rollback=True)
        launch = build_launch(manifest, args.old_dir, args.new_dir)
        if not args.dry_run:
            _write_json_atomic(Path(args.manifest), manifest)
            _write_json_atomic(_launch_path(args), launch)
            _append_audit(Path(args.audit), entry, allow_broken_tail=True)
        print(
            json.dumps(
                {
                    "ok": True,
                    "dry_run": bool(args.dry_run),
                    "transition": entry["transition"],
                    "coverage": entry["coverage"],
                    "gate": entry["gate"],
                    "rollback_cmd": entry["rollback_cmd"],
                },
                ensure_ascii=False,
                indent=2,
            )
        )
        return 0


def cmd_gate(args) -> int:
    manifest, _ = _load_context(args)
    result = _gate(manifest)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result["status"] == "PASS" else 1


def cmd_verify(args) -> int:
    entries = load_audit(args.audit)
    chain = verify_audit_chain(entries)
    print(
        json.dumps(
            {
                "ok": chain["ok"],
                "audit": str(Path(args.audit).resolve()),
                "lines": len(entries),
                "head": chain.get("head"),
                "legacy": chain["legacy"],
                "first_break": chain["error"],
            },
            ensure_ascii=False,
            indent=2,
        )
    )
    return 0 if chain["ok"] else 1


def _dispatch(launch: dict, cid: str) -> tuple:
    """Drill-only model of how the stub services act on one control command.

    Both sides decide independently from the generated launch config; sending
    nothing is the point. Returns (old_executions, new_executions, new_dry_runs).
    """
    cap = launch["capabilities"][cid]
    services = launch["services"]
    old_exec = int(
        services["old"]["enabled"] and cap["state"] in ("old", "shadow") and cap["old_write_enable"]
    )
    new_exec = int(
        services["new"]["enabled"] and cap["state"] == "new" and cap["new_write_enable"]
    )
    new_dry = int(
        services["new"]["enabled"] and cap["state"] == "shadow" and cap["new_read_only"]
    )
    return old_exec, new_exec, new_dry


def run_drill() -> dict:
    """Simulated rollback drill: stage in /tmp, shadow, new, kill, audit checks."""
    tmp = Path(tempfile.mkdtemp(prefix="iems-g5-drill-", dir="/tmp"))
    checks = {}
    stage = tmp / "stage"
    partitions = tmp / "partitions"
    for side in ("old", "new"):
        (stage / side).mkdir(parents=True)
        (stage / side / "RELEASE").write_text(f"{side} release\n", encoding="utf-8")
    shutil.copytree(stage / "old", partitions / "A")
    shutil.copytree(stage / "new", partitions / "B")
    checks["staged_copies"] = (partitions / "A/RELEASE").read_text() == "old release\n" and (
        partitions / "B/RELEASE"
    ).read_text() == "new release\n"

    manifest_path = tmp / "capabilities.json"
    audit_path = tmp / "switch-audit.jsonl"
    launch_path = tmp / "launch.json"
    caps = ["bms_aggregate", "pcs_control"]
    _write_json_atomic(
        manifest_path,
        {
            "schema": CAPABILITY_SCHEMA,
            "capabilities": [
                {
                    "id": cid,
                    "owner": "iems-dev",
                    "state": "old",
                    "evidence": [f"selftest:{cid}"],
                    "last_parity": None,
                }
                for cid in caps
            ],
        },
    )
    base = [
        "--manifest",
        str(manifest_path),
        "--audit",
        str(audit_path),
        "--launch-config",
        str(launch_path),
        "--old-dir",
        str(partitions / "A"),
        "--new-dir",
        str(partitions / "B"),
    ]

    def run(*argv):
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            code = main(base + list(argv))
        return code, output.getvalue()

    code, _ = run("switch", "--to", "shadow")
    checks["shadow_rc0"] = code == 0
    launch = _read_json(launch_path)
    checks["shadow_launch_authority_old"] = all(
        launch["capabilities"][cid]["authority"] == "old" for cid in caps
    )
    checks["shadow_launch_new_read_only"] = all(
        launch["capabilities"][cid]["new_write_enable"] is False
        and launch["capabilities"][cid]["new_read_only"] is True
        for cid in caps
    )
    checks["shadow_services_both_enabled"] = (
        launch["services"]["old"]["enabled"] and launch["services"]["new"]["enabled"]
    )
    checks["launch_release_dirs"] = (
        launch["services"]["old"]["release_dir"] == str(partitions / "A")
        and launch["services"]["new"]["release_dir"] == str(partitions / "B")
    )

    batch = [_dispatch(launch, cid) for cid in caps]
    checks["shadow_old_executes"] = all(old == 1 for old, _, _ in batch)
    checks["shadow_new_dry_runs"] = all(dry == 1 for _, _, dry in batch)
    checks["shadow_new_executions_zero"] = sum(new for _, new, _ in batch) == 0

    for cid in caps:
        report = tmp / f"parity-{cid}.json"
        _write_json_atomic(report, {"ok": True, "missing": 0, "extra": 0, "mismatches": 0})
        code, _ = run("switch", "--to", "new", "--capability", cid, "--parity-report", str(report))
        checks[f"new_{cid}_rc0"] = code == 0

    gate_code, gate_out = run("gate")
    gate_doc = json.loads(gate_out)
    checks["gate_pass"] = gate_code == 0 and gate_doc["status"] == "PASS"
    checks["gate_shadow_diff_zero"] = gate_doc["shadow_diff_max"] == 0

    launch = _read_json(launch_path)
    batch_new = [_dispatch(launch, cid) for cid in caps]
    checks["new_authority_executes"] = all(new == 1 for _, new, _ in batch_new)
    checks["new_old_executions_zero"] = sum(old for old, _, _ in batch_new) == 0
    checks["new_no_dry_run"] = sum(dry for _, _, dry in batch_new) == 0

    before_bytes = audit_path.read_bytes()
    code, _ = run("kill")
    after_bytes = audit_path.read_bytes()
    checks["kill_rc0"] = code == 0
    checks["audit_append_only"] = after_bytes.startswith(before_bytes) and len(
        after_bytes
    ) > len(before_bytes)
    manifest = _read_json(manifest_path)
    checks["kill_all_old"] = all(cap["state"] == "old" for cap in manifest["capabilities"])
    launch = _read_json(launch_path)
    checks["kill_launch_new_disabled"] = launch["services"]["new"]["enabled"] is False
    batch_kill = [_dispatch(launch, cid) for cid in caps]
    checks["kill_old_executes_only"] = all(old == 1 and new == 0 for old, new, _ in batch_kill)

    all_batches = batch + batch_new + batch_kill
    checks["no_double_write"] = all(old + new == 1 for old, new, _ in all_batches)

    entries = load_audit(audit_path)
    validate_audit(entries, caps)
    checks["audit_complete"] = len(entries) == 1 + len(caps) + 1
    checks["audit_guard_fields"] = all(set(AUDIT_FIELDS).issubset(entry) for entry in entries)
    checks["audit_kill_entry_rollback"] = entries[-1]["rollback"] is True
    checks["audit_coverage_sequence"] = [entry["coverage"]["new"] for entry in entries] == [
        0,
        1,
        2,
        0,
    ]
    checks["audit_gate_sequence"] = [entry["gate"] for entry in entries] == [
        "OPEN",
        "OPEN",
        "PASS",
        "OPEN",
    ]
    chain = verify_audit_chain(entries)
    checks["audit_chain_ok"] = chain["ok"] and chain["head"] == entries[-1]["hash"]

    lines = audit_path.read_text(encoding="utf-8").splitlines()
    tampered = json.loads(lines[1])
    tampered["gate"] = "PASS" if tampered["gate"] != "PASS" else "OPEN"
    tampered_path = tmp / "switch-audit-tampered.jsonl"
    tampered_path.write_text(
        "\n".join([lines[0], json.dumps(tampered, ensure_ascii=False)] + lines[2:]) + "\n",
        encoding="utf-8",
    )
    tamper = verify_audit_chain(load_audit(tampered_path))
    checks["audit_tamper_detected"] = not tamper["ok"] and tamper["line"] == 2

    legacy = {key: value for key, value in entries[0].items() if key not in ("hash", "prev_hash")}
    legacy_path = tmp / "switch-audit-legacy.jsonl"
    legacy_path.write_text(json.dumps(legacy, ensure_ascii=False) + "\n", encoding="utf-8")
    old_format = verify_audit_chain(load_audit(legacy_path))
    checks["audit_legacy_version_reported"] = (
        not old_format["ok"] and old_format["legacy"] and "version 0" in old_format["error"]
    )
    result = {
        "ok": all(checks.values()),
        "dir": str(tmp),
        "old_dir": str(partitions / "A"),
        "new_dir": str(partitions / "B"),
        "checks": checks,
        "audit": entries,
    }
    if result["ok"]:
        shutil.rmtree(tmp, ignore_errors=True)
        result["dir_removed"] = True
    return result


def cmd_selftest(args) -> int:
    result = run_drill()
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0 if result["ok"] else 1


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="G5 old/shadow/new switch controller")
    parser.add_argument("--manifest", default=None, help="capability manifest JSON")
    parser.add_argument("--audit", default=None, help="hash-chained switch-audit.jsonl")
    parser.add_argument("--launch-config", default=None, help="generated launch JSON")
    parser.add_argument("--old-dir", default=DEFAULT_OLD_DIR)
    parser.add_argument("--new-dir", default=DEFAULT_NEW_DIR)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("status", help="print capability states, coverage and gate")
    switch = sub.add_parser("switch", help="move old->shadow or shadow->new")
    switch.add_argument("--to", required=True, choices=["shadow", "new"])
    switch.add_argument("--capability", action="append", default=[])
    switch.add_argument("--parity-report", default=None)
    switch.add_argument("--dry-run", action="store_true")
    kill = sub.add_parser("kill", help="kill switch: every capability back to old")
    kill.add_argument("--dry-run", action="store_true")
    sub.add_parser("gate", help="G5 gate: coverage 100% and shadow diff 0")
    sub.add_parser("verify", help="verify the audit hash chain line by line")
    sub.add_parser("selftest", help="simulated switch + rollback drill")
    return parser


def main(argv=None) -> int:
    args = build_parser().parse_args(argv)
    if args.command == "selftest":
        return cmd_selftest(args)
    if not args.audit:
        print("run_switch: --audit is required", file=sys.stderr)
        return 2
    if args.command != "verify" and not args.manifest:
        print("run_switch: --manifest is required", file=sys.stderr)
        return 2
    handlers = {
        "status": cmd_status,
        "switch": cmd_switch,
        "kill": cmd_kill,
        "gate": cmd_gate,
        "verify": cmd_verify,
    }
    try:
        return handlers[args.command](args)
    except PolicyError as exc:
        print(f"run_switch: refused: {exc}", file=sys.stderr)
        return 1
    except SwitchError as exc:
        print(f"run_switch: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
