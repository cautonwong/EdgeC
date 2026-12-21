#!/usr/bin/env python3
"""Focused tests for the G5 switch controller and its simulated rollback drill."""

import contextlib
import fcntl
import io
import json
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

import run_switch


class SwitchTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="iems-g5-test-", dir="/tmp"))
        self.manifest_path = self.tmp / "capabilities.json"
        self.audit_path = self.tmp / "switch-audit.jsonl"
        self.launch_path = self.tmp / "launch.json"
        self.write_manifest()

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def write_manifest(self, overrides=None):
        overrides = overrides or {}
        caps = []
        for cid in ("cap_a", "cap_b"):
            cap = {
                "id": cid,
                "owner": "iems-dev",
                "state": "old",
                "evidence": [f"selftest:{cid}"],
                "last_parity": None,
            }
            cap.update(overrides.get(cid, {}))
            caps.append(cap)
        self.manifest_path.write_text(
            json.dumps({"schema": run_switch.CAPABILITY_SCHEMA, "capabilities": caps}),
            encoding="utf-8",
        )

    def read_manifest(self):
        return json.loads(self.manifest_path.read_text(encoding="utf-8"))

    def states(self):
        return {cap["id"]: cap["state"] for cap in self.read_manifest()["capabilities"]}

    def run_switch(self, *argv):
        stdout, stderr = io.StringIO(), io.StringIO()
        base = [
            "--manifest",
            str(self.manifest_path),
            "--audit",
            str(self.audit_path),
            "--launch-config",
            str(self.launch_path),
        ]
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = run_switch.main(base + list(argv))
        return code, stdout.getvalue(), stderr.getvalue()

    def parity_report(self, name, **counts):
        report = {"ok": True, "missing": 0, "extra": 0, "mismatches": 0}
        report.update(counts)
        path = self.tmp / name
        path.write_text(json.dumps(report), encoding="utf-8")
        return path

    def test_selftest_drill(self):
        result = run_switch.run_drill()
        self.assertTrue(result["ok"], json.dumps(result["checks"], indent=2))
        self.assertEqual(len(result["audit"]), 4)
        self.assertTrue(result["checks"]["shadow_new_executions_zero"])
        self.assertTrue(result["checks"]["no_double_write"])
        self.assertTrue(result["checks"]["audit_append_only"])
        self.assertTrue(result["checks"]["audit_complete"])
        self.assertEqual(
            [entry["coverage"]["new"] for entry in result["audit"]], [0, 1, 2, 0]
        )

    def test_new_requires_shadow_state(self):
        code, _, stderr = self.run_switch("switch", "--to", "new", "--capability", "cap_a")
        self.assertEqual(code, 1)
        self.assertIn("only shadow->new", stderr)
        self.assertEqual(self.states(), {"cap_a": "old", "cap_b": "old"})
        self.assertFalse(self.audit_path.exists())

    def test_new_requires_zero_shadow_diff(self):
        self.write_manifest({"cap_a": {"state": "shadow", "last_parity": {"shadow_diff": 3}}})
        code, _, stderr = self.run_switch("switch", "--to", "new", "--capability", "cap_a")
        self.assertEqual(code, 1)
        self.assertIn("shadow_diff=3", stderr)
        self.assertEqual(self.states()["cap_a"], "shadow")

        bad = self.parity_report("bad.json", ok=False, mismatches=1)
        code, _, _ = self.run_switch(
            "switch", "--to", "new", "--capability", "cap_a", "--parity-report", str(bad)
        )
        self.assertEqual(code, 1)
        self.assertEqual(self.states()["cap_a"], "shadow")

    def test_shadow_config_is_read_only_and_gate_waits_for_100(self):
        code, _, _ = self.run_switch("switch", "--to", "shadow")
        self.assertEqual(code, 0)
        launch = json.loads(self.launch_path.read_text(encoding="utf-8"))
        for cid in ("cap_a", "cap_b"):
            self.assertEqual(launch["capabilities"][cid]["authority"], "old")
            self.assertFalse(launch["capabilities"][cid]["new_write_enable"])
            self.assertTrue(launch["capabilities"][cid]["new_read_only"])
            self.assertEqual(run_switch._dispatch(launch, cid), (1, 0, 1))

        code, out, _ = self.run_switch("gate")
        self.assertEqual(code, 1)
        self.assertEqual(json.loads(out)["status"], "OPEN")

        self.write_manifest(
            {
                "cap_a": {"state": "shadow", "last_parity": {"shadow_diff": 0}},
                "cap_b": {"state": "shadow", "last_parity": {"shadow_diff": 0}},
            }
        )
        # Fresh audit because the manifest changed by hand; drop the old audit.
        self.audit_path.unlink()
        code, _, _ = self.run_switch("switch", "--to", "new", "--capability", "cap_a")
        self.assertEqual(code, 0)
        code, _, _ = self.run_switch("gate")
        self.assertEqual(code, 1)
        code, _, _ = self.run_switch("switch", "--to", "new", "--capability", "cap_b")
        self.assertEqual(code, 0)
        code, out, _ = self.run_switch("gate")
        self.assertEqual(code, 0)
        self.assertEqual(json.loads(out)["status"], "PASS")
        self.assertEqual(json.loads(out)["coverage"]["pct"], 100.0)

    def test_manifest_drift_is_refused_except_by_kill(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)

        doc = self.read_manifest()
        doc["capabilities"][0]["state"] = "old"  # hand edit, no audit line
        self.manifest_path.write_text(json.dumps(doc), encoding="utf-8")

        code, _, stderr = self.run_switch("status")
        self.assertEqual(code, 2)
        self.assertIn("drifted", stderr)
        code, _, stderr = self.run_switch("switch", "--to", "shadow")
        self.assertEqual(code, 2)
        self.assertIn("drifted", stderr)

        # Emergency kill converges to old and records a rollback audit line.
        code, _, stderr = self.run_switch("kill")
        self.assertEqual(code, 0, stderr)
        self.assertEqual(self.states(), {"cap_a": "old", "cap_b": "old"})
        entries = run_switch.load_audit(self.audit_path)
        self.assertEqual(len(entries), 2)
        self.assertTrue(entries[-1]["rollback"])
        self.assertEqual(entries[-1]["states_after"], {"cap_a": "old", "cap_b": "old"})
        run_switch.validate_audit(entries, ["cap_a", "cap_b"])
        self.assertTrue(run_switch.verify_audit_chain(entries)["ok"])

    def test_kill_is_one_command_and_audit_stays_append_only(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)
        for cid in ("cap_a", "cap_b"):
            report = self.parity_report(f"{cid}.json")
            code, _, _ = self.run_switch(
                "switch", "--to", "new", "--capability", cid, "--parity-report", str(report)
            )
            self.assertEqual(code, 0)

        before = self.audit_path.read_bytes()
        code, _, _ = self.run_switch("kill")
        self.assertEqual(code, 0)
        after = self.audit_path.read_bytes()
        self.assertTrue(after.startswith(before))
        self.assertEqual(len(after.splitlines()), 4)
        self.assertEqual(self.states(), {"cap_a": "old", "cap_b": "old"})
        launch = json.loads(self.launch_path.read_text(encoding="utf-8"))
        self.assertFalse(launch["services"]["new"]["enabled"])
        for cid in ("cap_a", "cap_b"):
            self.assertEqual(run_switch._dispatch(launch, cid), (1, 0, 0))

        kill_entry = json.loads(after.splitlines()[-1])
        self.assertTrue(kill_entry["rollback"])
        self.assertIn("kill", kill_entry["rollback_cmd"])
        for field in run_switch.AUDIT_FIELDS:
            self.assertIn(field, kill_entry)
        run_switch.validate_audit(
            run_switch.load_audit(self.audit_path), ["cap_a", "cap_b"]
        )

    def test_audit_hash_chain_verifies(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)
        entries = run_switch.load_audit(self.audit_path)
        self.assertEqual(entries[0]["prev_hash"], run_switch.CHAIN_GENESIS)
        for before, after in zip(entries, entries[1:]):
            self.assertEqual(after["prev_hash"], before["hash"])
        self.assertTrue(run_switch.verify_audit_chain(entries)["ok"])

        code, out, _ = self.run_switch("verify")
        self.assertEqual(code, 0)
        doc = json.loads(out)
        self.assertTrue(doc["ok"])
        self.assertEqual(doc["head"], entries[-1]["hash"])

    def test_verify_reports_tampered_line_and_refuses_switch(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)
        lines = self.audit_path.read_text(encoding="utf-8").splitlines()
        entry = json.loads(lines[0])
        entry["coverage"]["new"] = 1  # tamper without recomputing hash
        lines[0] = json.dumps(entry)
        self.audit_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

        code, out, _ = self.run_switch("verify")
        self.assertEqual(code, 1)
        doc = json.loads(out)
        self.assertFalse(doc["ok"])
        self.assertFalse(doc["legacy"])
        self.assertIn("line 1", doc["first_break"])

        code, _, stderr = self.run_switch("switch", "--to", "shadow")
        self.assertEqual(code, 2)
        self.assertIn("hash chain broken", stderr)

        # Kill force-converges to old despite the broken chain and appends an
        # audit record; verify still reports the original break.
        code, _, stderr = self.run_switch("kill")
        self.assertEqual(code, 0, stderr)
        self.assertEqual(self.states(), {"cap_a": "old", "cap_b": "old"})
        entries = run_switch.load_audit(self.audit_path)
        self.assertEqual(len(entries), 2)
        self.assertTrue(entries[-1]["rollback"])
        code, out, _ = self.run_switch("verify")
        self.assertEqual(code, 1)
        self.assertIn("line 1", json.loads(out)["first_break"])

    def test_verify_rejects_stripped_hash_in_chained_audit(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)
        for cid in ("cap_a", "cap_b"):
            report = self.parity_report(f"{cid}.json")
            code, _, _ = self.run_switch(
                "switch", "--to", "new", "--capability", cid, "--parity-report", str(report)
            )
            self.assertEqual(code, 0)
        lines = self.audit_path.read_text(encoding="utf-8").splitlines()
        entry = json.loads(lines[0])
        del entry["hash"]
        del entry["prev_hash"]
        lines[0] = json.dumps(entry)
        self.audit_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

        # Stripping the chain fields from line 1 must not downgrade to legacy.
        chain = run_switch.verify_audit_chain(run_switch.load_audit(self.audit_path))
        self.assertFalse(chain["ok"])
        self.assertFalse(chain["legacy"])
        self.assertIn("line 1", chain["error"])

        code, out, _ = self.run_switch("verify")
        self.assertEqual(code, 1)
        doc = json.loads(out)
        self.assertFalse(doc["ok"])
        self.assertFalse(doc["legacy"])

        report = self.parity_report("cap_a.json")
        code, _, stderr = self.run_switch(
            "switch", "--to", "new", "--capability", "cap_a", "--parity-report", str(report)
        )
        self.assertEqual(code, 2)
        self.assertIn("hash chain broken", stderr)

        code, _, stderr = self.run_switch("kill")
        self.assertEqual(code, 0, stderr)
        self.assertEqual(self.states(), {"cap_a": "old", "cap_b": "old"})
        self.assertEqual(len(self.audit_path.read_text(encoding="utf-8").splitlines()), 4)

    def test_verify_detects_deleted_line(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)
        for cid in ("cap_a", "cap_b"):
            report = self.parity_report(f"{cid}.json")
            code, _, _ = self.run_switch(
                "switch", "--to", "new", "--capability", cid, "--parity-report", str(report)
            )
            self.assertEqual(code, 0)
        lines = self.audit_path.read_text(encoding="utf-8").splitlines()
        self.audit_path.write_text("\n".join([lines[0], lines[2]]) + "\n", encoding="utf-8")

        code, out, _ = self.run_switch("verify")
        self.assertEqual(code, 1)
        self.assertIn("line 2", json.loads(out)["first_break"])

    def test_verify_reports_legacy_format_without_crashing(self):
        legacy = {
            "time": "2026-12-11T00:00:00Z",
            "capability": "ALL",
            "transition": "old->shadow",
            "coverage": {"new": 0, "total": 2, "pct": 0.0},
            "gate": "OPEN",
            "rollback": False,
            "rollback_cmd": "run_switch.py kill",
            "states_after": {"cap_a": "old", "cap_b": "old"},
        }
        self.audit_path.write_text(json.dumps(legacy) + "\n", encoding="utf-8")

        code, out, _ = self.run_switch("verify")
        self.assertEqual(code, 1)
        doc = json.loads(out)
        self.assertTrue(doc["legacy"])
        self.assertIn("version 0", doc["first_break"])

        # Legacy lines stay readable: the next switch starts a new chain root.
        code, _, _ = self.run_switch("switch", "--to", "shadow")
        self.assertEqual(code, 0)
        entries = run_switch.load_audit(self.audit_path)
        self.assertEqual(entries[-1]["prev_hash"], run_switch.CHAIN_GENESIS)
        self.assertEqual(entries[-1]["hash"], run_switch.audit_hash(entries[-1]))

    def test_kill_records_audit_when_audit_tail_is_corrupt(self):
        self.assertEqual(self.run_switch("switch", "--to", "shadow")[0], 0)
        with open(self.audit_path, "a", encoding="utf-8") as handle:
            handle.write("not-json-tail\n")

        code, _, stderr = self.run_switch("kill")
        self.assertEqual(code, 0, stderr)
        self.assertEqual(self.states(), {"cap_a": "old", "cap_b": "old"})
        last_line = self.audit_path.read_text(encoding="utf-8").splitlines()[-1]
        entry = json.loads(last_line)
        self.assertTrue(entry["rollback"])
        self.assertEqual(entry["states_after"], {"cap_a": "old", "cap_b": "old"})
        self.assertEqual(entry["hash"], run_switch.audit_hash(entry))

    def test_switch_waits_for_state_lock(self):
        lock_path = Path(f"{self.audit_path}.lock")
        lock_file = open(lock_path, "a+", encoding="utf-8")
        fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX)
        proc = None
        try:
            proc = subprocess.Popen(
                [
                    sys.executable,
                    str(run_switch.__file__),
                    "--manifest",
                    str(self.manifest_path),
                    "--audit",
                    str(self.audit_path),
                    "--launch-config",
                    str(self.launch_path),
                    "switch",
                    "--to",
                    "shadow",
                ],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            time.sleep(0.3)
            self.assertIsNone(proc.poll(), "switch did not block on the state lock")
            self.assertFalse(self.audit_path.exists())
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)
            _, stderr = proc.communicate(timeout=5)
            self.assertEqual(proc.returncode, 0, stderr)
            self.assertEqual(self.states(), {"cap_a": "shadow", "cap_b": "shadow"})
            self.assertTrue(run_switch.verify_audit_chain(
                run_switch.load_audit(self.audit_path)
            )["ok"])
        finally:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)
            lock_file.close()
            if proc is not None and proc.poll() is None:
                proc.kill()
                proc.wait()

    def test_validate_audit_rejects_backward_transition(self):
        def entry(new, states, rollback=False):
            return {
                "time": "2026-12-11T00:00:00Z",
                "capability": "ALL",
                "transition": "x->y",
                "coverage": {"new": new, "total": 2, "pct": new * 50.0},
                "gate": "OPEN",
                "rollback": rollback,
                "rollback_cmd": "run_switch.py kill",
                "states_after": states,
            }

        good = entry(1, {"cap_a": "new", "cap_b": "shadow"})
        backward = entry(0, {"cap_a": "shadow", "cap_b": "shadow"})
        with self.assertRaises(run_switch.SwitchError):
            run_switch.validate_audit([good, backward], ["cap_a", "cap_b"])
        rollback = entry(0, {"cap_a": "old", "cap_b": "old"}, rollback=True)
        run_switch.validate_audit([good, rollback], ["cap_a", "cap_b"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
