#!/usr/bin/env python3
"""End-to-end tests for tools/ts_eapp.py (stdlib unittest).

Covers the one-command TypeScript `.eapp` workflow: scaffold generation and
input validation, init -> build -> verify -> local-sim, tamper rejection
(payload or signature byte flipped -> sim exits non-zero before any script
runs), key non-overwrite on repeated builds, scaffold .gitignore, and the
edit -> rebuild -> changed-sim-output loop.

``edgeos-pack`` discovery reuses tools/ts_eapp.py's order.  When no pack
binary exists the test class triggers the same auto-build path (`build-ts-eapp`
configure + edgeos-pack target, ~20s); only a missing toolchain prerequisite
skips by name.  Subprocesses get EDGEC_PACK_BIN pointing at the discovered
binary.
"""

import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import ts_eapp  # noqa: E402

TOOL = os.path.join(HERE, "ts_eapp.py")
APP_NAME_PLACEHOLDER = '"app." + APP_NAME + ".value"'


def _run_tool(args, pack_bin, timeout=180):
    env = dict(os.environ)
    env["EDGEC_PACK_BIN"] = pack_bin
    return subprocess.run(
        [sys.executable, TOOL, *args],
        cwd=ROOT, env=env, capture_output=True, text=True, timeout=timeout)


def _envelope_payload_range(data):
    """Return (payload_start, payload_len) for a built .eapp package."""
    if data[:9] != b"EDGEAPP1\n":
        raise AssertionError("test package magic mismatch")
    pos = 9 + 32
    manifest_len = struct.unpack("<I", data[pos:pos + 4])[0]
    pos += 4 + manifest_len
    payload_len = struct.unpack("<I", data[pos:pos + 4])[0]
    return pos + 4, payload_len


class TsEappTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # CI has no prebuilt pack binary: trigger the auto-build path here
        # (~13s configure + ~9s target build, accepted for this gate).
        try:
            cls.pack = ts_eapp.resolve_pack_bin(None, auto_build=True)
        except ts_eapp.ToolError as exc:
            raise unittest.SkipTest(
                f"edgeos-pack unavailable and auto-build failed: {exc}")

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.tmp = self._tmp.name
        self.app = os.path.join(self.tmp, "demo-app")

    def _init(self, name="demo-app", out=None):
        out = self.app if out is None else out
        proc = _run_tool(["init", name, "--out", out], self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        return proc

    def _all(self, name="demo-app"):
        proc = _run_tool(["all", name, "--out", self.app], self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        return proc

    def test_init_scaffold_files_and_manifest(self):
        self._init()
        for filename in ("main.ts", "manifest.json", "sim.json",
                         ".gitignore", "README.md"):
            self.assertTrue(
                os.path.isfile(os.path.join(self.app, filename)),
                f"missing scaffold file {filename}")
        with open(os.path.join(self.app, "manifest.json"),
                  encoding="utf-8") as handle:
            manifest = json.load(handle)
        self.assertEqual(manifest["abi"], 2)
        self.assertEqual(manifest["id"], "demo-app")
        self.assertEqual(manifest["language"], "ts")
        self.assertEqual(manifest["execution_profile"], "script")
        self.assertEqual(manifest["entry"], "main.js")
        self.assertEqual(manifest["entry_sha256"], "0" * 64)
        caps = manifest["capabilities"]
        self.assertIs(caps["log"], True)
        self.assertEqual(caps["tags"]["read"], ["U_A"])
        self.assertTrue(caps["tags"]["reason"])
        self.assertEqual(caps["points"]["publish"], ["app.demo-app.value"])
        self.assertTrue(caps["points"]["reason"])
        limits = manifest["limits"]
        self.assertEqual(limits["heapKb"], 256)
        self.assertEqual(limits["cpuMsPerSec"], 500)
        self.assertEqual(limits["storage_kb"], 64)
        for key in ("callsPerSec", "publishPerSec", "pidsMax"):
            self.assertIn(key, limits)
        with open(os.path.join(self.app, "main.ts"), encoding="utf-8") as handle:
            main_ts = handle.read()
        for token in ("interface ", "type ", " as ", "clamp<",
                      "edgeos.point_resolve", "edgeos.point_read",
                      "edgeos.point_publish", "edgeos.log",
                      "edgeos.health_report", APP_NAME_PLACEHOLDER):
            self.assertIn(token, main_ts)
        with open(os.path.join(self.app, "sim.json"), encoding="utf-8") as handle:
            sim = json.load(handle)
        self.assertEqual(sim["points"]["U_A"], [220.0, 221.0, 220.5, 222.5])
        with open(os.path.join(self.app, ".gitignore"), encoding="utf-8") as handle:
            ignore = handle.read()
        self.assertIn("keys/", ignore)
        self.assertIn("dist/", ignore)
        with open(os.path.join(self.app, "README.md"), encoding="utf-8") as handle:
            readme = handle.read()
        self.assertIn("不是真机", readme)
        self.assertIn("私钥", readme)

    def test_init_rejects_invalid_name(self):
        for index, name in enumerate(("Bad", "1app", "my_app", "a b", "app!",
                                      "a" * 64)):
            out = os.path.join(self.tmp, f"bad-{index}")
            proc = _run_tool(["init", name, "--out", out], self.pack)
            self.assertNotEqual(proc.returncode, 0, name)
            self.assertIn("invalid app name", proc.stderr)
            self.assertFalse(os.path.exists(out), name)

    def test_init_refuses_nonempty_dir_without_force(self):
        os.makedirs(self.app)
        keep = os.path.join(self.app, "keep.txt")
        with open(keep, "w", encoding="utf-8") as handle:
            handle.write("user data\n")
        proc = _run_tool(["init", "demo-app", "--out", self.app], self.pack)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("not empty", proc.stderr)
        self.assertFalse(os.path.exists(os.path.join(self.app, "main.ts")))
        with open(keep, encoding="utf-8") as handle:
            self.assertEqual(handle.read(), "user data\n")
        proc = _run_tool(["init", "demo-app", "--out", self.app, "--force"],
                         self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertTrue(os.path.isfile(os.path.join(self.app, "main.ts")))
        self.assertTrue(os.path.isfile(keep))

    def test_all_end_to_end(self):
        proc = self._all()
        package = os.path.join(self.app, "dist", "demo-app-1.0.0.eapp")
        self.assertTrue(os.path.isfile(package), "signed package missing")
        verify = subprocess.run(
            [self.pack, "verify", "--package", package,
             "--pubkey", os.path.join(self.app, "keys", "edgec-eapp.pub")],
            capture_output=True, text=True)
        self.assertEqual(verify.returncode, 0, verify.stdout + verify.stderr)
        self.assertIn("ok id=demo-app version=1.0.0", verify.stdout)
        out = proc.stdout + proc.stderr
        # Independent expectation from the template + sim.json defaults:
        # (220.0 + 221.0 + 220.5 + 222.5) / 4 = 221.0.
        self.assertIn("publish app.demo-app.value = 221 quality=good", out)
        self.assertIn("[sim] done reads=4 publishes=1 logs=1 health=1 denied=0",
                      out)
        self.assertIn("[sim] health online errors=0", out)
        again = _run_tool(["sim", self.app], self.pack)
        self.assertEqual(again.returncode, 0, again.stdout + again.stderr)
        self.assertIn("sim host cached", again.stdout)

    def test_tamper_payload_or_signature_rejected(self):
        self._all()
        package = os.path.join(self.app, "dist", "demo-app-1.0.0.eapp")
        pubkey = os.path.join(self.app, "keys", "edgec-eapp.pub")
        with open(package, "rb") as handle:
            original = handle.read()

        payload_start, payload_len = _envelope_payload_range(original)
        payload_tampered = bytearray(original)
        payload_tampered[payload_start + payload_len // 2] ^= 0x01
        sig_tampered = bytearray(original)
        sig_tampered[-1] ^= 0x01
        for label, data in (("payload", bytes(payload_tampered)),
                            ("signature", bytes(sig_tampered))):
            bad = os.path.join(self.tmp, f"tampered-{label}.eapp")
            with open(bad, "wb") as handle:
                handle.write(data)
            proc = _run_tool(
                ["sim", self.app, "--package", bad, "--pubkey", pubkey],
                self.pack)
            out = proc.stdout + proc.stderr
            self.assertNotEqual(proc.returncode, 0, f"{label} tamper accepted")
            self.assertNotIn("[sim] publish", out, label)
            self.assertNotIn("[sim] done", out, label)
            self.assertIn("verification failed", proc.stderr, label)

    def test_sim_has_no_verify_bypass_flag(self):
        self._init()
        proc = _run_tool(["sim", self.app, "--no-verify"], self.pack)
        self.assertNotEqual(proc.returncode, 0)
        self.assertNotIn("[sim] publish", proc.stdout)

    def test_build_does_not_overwrite_keys(self):
        self._all()
        seed = os.path.join(self.app, "keys", "edgec-eapp.seed")
        with open(seed, "rb") as handle:
            first = hashlib.sha256(handle.read()).hexdigest()
        proc = _run_tool(["build", self.app], self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("reusing keys/edgec-eapp.seed", proc.stdout)
        with open(seed, "rb") as handle:
            second = hashlib.sha256(handle.read()).hexdigest()
        self.assertEqual(first, second, "seed was overwritten on rebuild")

    def test_main_ts_edit_changes_sim_output(self):
        self._all()
        main_ts = os.path.join(self.app, "main.ts")
        with open(main_ts, encoding="utf-8") as handle:
            source = handle.read()
        old = "const CLAMP_HIGH: number = 300.0;"
        new = "const CLAMP_HIGH: number = 200.0;"
        self.assertIn(old, source)
        with open(main_ts, "w", encoding="utf-8", newline="") as handle:
            handle.write(source.replace(old, new))
        proc = _run_tool(["build", self.app], self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        proc = _run_tool(["sim", self.app], self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        out = proc.stdout + proc.stderr
        self.assertIn("publish app.demo-app.value = 200 quality=good", out)
        self.assertNotIn("publish app.demo-app.value = 221", out)

    def test_sim_repeats_last_value_and_reports_missing_point(self):
        self._all()
        sim_json = os.path.join(self.app, "sim.json")
        with open(sim_json, "w", encoding="utf-8") as handle:
            json.dump({"points": {"U_A": [220.0, 221.0]}}, handle)
        proc = _run_tool(["sim", self.app], self.pack)
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        # Read sequence 220, 221, 221, 221 -> average 220.75.
        self.assertIn("publish app.demo-app.value = 220.75 quality=good",
                      proc.stdout + proc.stderr)
        with open(sim_json, "w", encoding="utf-8") as handle:
            json.dump({"points": {}}, handle)
        proc = _run_tool(["sim", self.app], self.pack)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("no values configured for read point 'U_A'", proc.stderr)
        self.assertNotIn("[sim] publish", proc.stdout)

    def _manifest_path(self, appdir):
        return os.path.join(appdir, "manifest.json")

    def _rewrite_manifest(self, appdir, mutate):
        path = self._manifest_path(appdir)
        with open(path, encoding="utf-8") as handle:
            manifest = json.load(handle)
        mutate(manifest)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(manifest, handle, indent=1, sort_keys=True)

    def test_build_rejects_path_traversal_entries_before_writes(self):
        def tree_files(root):
            found = set()
            for base, _dirs, files in os.walk(root):
                for name in files:
                    found.add(os.path.relpath(os.path.join(base, name), root))
            return found

        bad_entries = ("../evil.js", "sub/dir.js", "/abs/evil.js",
                       "..\\evil.js", ".js")
        for index, entry in enumerate(bad_entries):
            app = os.path.join(self.tmp, f"traversal-{index}")
            self._init(out=app)
            with open(os.path.join(app, "main.ts"), encoding="utf-8") as h:
                scaffold_ts = h.read()
            # Materialize the traversed .ts source when it lands under the
            # test tmp tree, so the pre-fix code would actually reach the write.
            source_name = entry[:-3] + ".ts"
            fixture = os.path.join(app, source_name)
            if os.path.commonpath(
                    [os.path.abspath(self.tmp), os.path.abspath(fixture)]
            ) == os.path.abspath(self.tmp):
                os.makedirs(os.path.dirname(fixture), exist_ok=True)
                with open(fixture, "w", encoding="utf-8", newline="") as h:
                    h.write(scaffold_ts)
            self._rewrite_manifest(
                app, lambda manifest, entry=entry: manifest.update(
                    {"entry": entry}))
            before = tree_files(self.tmp)
            with self.assertRaises(ts_eapp.ToolError, msg=entry):
                ts_eapp.cmd_build(app, self.pack, True)
            self.assertFalse(
                os.path.exists(os.path.join(app, "dist")), entry)
            self.assertEqual(tree_files(self.tmp), before,
                             f"failed build wrote files for {entry!r}")

    def test_build_rejects_non_script_execution_profile_before_writes(self):
        for label, mutate in (
                ("wasm",
                 lambda manifest: manifest.update(
                     {"execution_profile": "wasm"})),
                ("missing",
                 lambda manifest: manifest.pop("execution_profile", None))):
            app = os.path.join(self.tmp, f"profile-{label}")
            self._init(out=app)
            self._rewrite_manifest(app, mutate)
            with self.assertRaises(ts_eapp.ToolError, msg=label):
                ts_eapp.cmd_build(app, self.pack, True)
            self.assertFalse(
                os.path.exists(os.path.join(app, "dist")), label)

    def test_derive_sim_config_rejects_non_script_signed_manifest(self):
        self._init()
        path = self._manifest_path(self.app)
        with open(path, encoding="utf-8") as handle:
            manifest = json.load(handle)
        for label, mutate in (
                ("wasm",
                 lambda m: m.update({"execution_profile": "wasm"})),
                ("missing", lambda m: m.pop("execution_profile", None))):
            bad = dict(manifest)
            mutate(bad)
            with self.assertRaises(ts_eapp.ToolError, msg=label):
                ts_eapp.derive_sim_config(self.app, bad)

    def test_build_rejects_symlink_source_outside_appdir(self):
        self._init()
        outside = os.path.join(self.tmp, "outside-main.ts")
        with open(os.path.join(self.app, "main.ts"), encoding="utf-8") as h:
            source = h.read()
        with open(outside, "w", encoding="utf-8", newline="") as handle:
            handle.write(source)
        main_ts = os.path.join(self.app, "main.ts")
        os.remove(main_ts)
        try:
            os.symlink(outside, main_ts)
        except (OSError, NotImplementedError) as exc:
            self.skipTest(f"symlinks unsupported: {exc}")
        with self.assertRaises(ts_eapp.ToolError):
            ts_eapp.cmd_build(self.app, self.pack, True)
        self.assertFalse(os.path.exists(os.path.join(self.app, "dist")))

    def test_build_rejects_symlink_dist_outside_appdir(self):
        self._init()
        outside = os.path.join(self.tmp, "outside-dist")
        os.makedirs(outside)
        dist = os.path.join(self.app, "dist")
        try:
            os.symlink(outside, dist)
        except (OSError, NotImplementedError) as exc:
            self.skipTest(f"symlinks unsupported: {exc}")
        with self.assertRaises(ts_eapp.ToolError):
            ts_eapp.cmd_build(self.app, self.pack, True)
        self.assertEqual(os.listdir(outside), [])

    def test_sim_host_parse_u32_rejects_signs(self):
        self._init()
        try:
            host = ts_eapp.build_sim_host(self.app)
        except ts_eapp.ToolError as exc:
            if "prerequisite" in str(exc) or "gcc not found" in str(exc):
                self.skipTest(f"sim host prerequisite missing: {exc}")
            raise
        payload = os.path.join(self.tmp, "payload.js")
        with open(payload, "w", encoding="utf-8") as handle:
            handle.write('edgeos.log("info", "ok");\n')

        def run_config(text):
            cfg = os.path.join(self.tmp, "sim.cfg")
            with open(cfg, "w", encoding="utf-8") as handle:
                handle.write(text)
            return subprocess.run([host, payload, cfg], capture_output=True,
                                  text=True, timeout=30)

        good = run_config("log 1\nheap_kb 256\ntimeout_ms 100\n")
        self.assertEqual(good.returncode, 0, good.stdout + good.stderr)
        self.assertIn("[sim] log info: ok", good.stdout)

        bad_configs = (
            ("heap_kb -1", "log 1\ntimeout_ms 100\nheap_kb -1\n"),
            ("timeout_ms +5", "log 1\nheap_kb 256\ntimeout_ms +5\n"),
            ("timeout_ms -5", "log 1\nheap_kb 256\ntimeout_ms -5\n"),
            ("heap_kb +16", "log 1\ntimeout_ms 100\nheap_kb +16\n"),
        )
        for label, text in bad_configs:
            proc = run_config(text)
            self.assertNotEqual(proc.returncode, 0, label)
            self.assertNotIn("[sim] log info: ok", proc.stdout, label)


if __name__ == "__main__":
    unittest.main(verbosity=2)
