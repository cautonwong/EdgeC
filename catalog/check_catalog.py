#!/usr/bin/env python3
"""Validate catalog/seeds/index.json against the repo and run verifies.

Checks:
- index parses; 10-15 seeds; names unique; type/status in vocabulary
- every non-planned seed path exists; planned seeds must have path null
- at least 3 seeds are "runnable"; runnable is a hard rule, not a
  label: it requires a manifest-schema verify AND a real build/run
  verify (gcc-run or clang-wasm). gcc-syntax alone is "validated".
- runnable/validated seeds declare verify steps and every step passes:
  manifest-schema (ABI v1/v2 subset mirroring the rules exercised by
  tests/test_app_manifest_schema.c -- the canonical validator remains
  the C one), gcc-syntax, gcc-run, clang-wasm, python-compile,
  yaml-parse
- manifest-only seeds' declared verify steps (if any) also pass

A missing prerequisite (compiler, header dir, PyYAML) is a failure
with a named reason, never a silent skip: a seed that cannot be
checked here must be downgraded in the index, not waved through.

Usage: python3 catalog/check_catalog.py [--root .] [--selftest]
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

TYPES = {"eapp-native", "eapp-wasm", "sidecar", "algo-lib",
         "driver-lib", "product-profile", "device-profile",
         "product-example"}
STATUSES = {"runnable", "validated", "manifest-only", "planned"}
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")


def manifest_schema_errors(path):
    """Subset of the ABI manifest rules; see module docstring."""
    try:
        with open(path, encoding="utf-8") as f:
            m = json.load(f)
    except (OSError, json.JSONDecodeError) as exc:
        return [f"manifest unreadable: {exc}"]
    errors = []
    for key in ("abi", "id", "version", "language",
                "execution_profile", "entry"):
        if key not in m:
            errors.append(f"missing required field {key}")
    abi = m.get("abi")
    if abi not in (1, 2):
        errors.append(f"abi must be 1 or 2, got {abi!r}")
    limits = m.get("limits") or {}
    if abi == 2:
        if "storage_kb" not in limits:
            errors.append("abi 2 requires limits.storage_kb")
        if "storageKb" in limits:
            errors.append("abi 2 forbids legacy limits.storageKb")
    if m.get("execution_profile") == "native":
        if abi != 2:
            errors.append("native profile requires abi 2")
        if not SHA256_RE.match(str(m.get("entry_sha256", ""))):
            errors.append("native profile requires 64-hex entry_sha256")
    egress = (m.get("capabilities") or {}).get("egress")
    if isinstance(egress, dict):
        for host in egress.get("hosts", []):
            if "*" in host:
                errors.append(f"wildcard egress host {host!r}")
    return errors


def run_verify(root, step):
    """Return error string or None."""
    kind = step.get("kind")
    def full(rel):
        return os.path.join(root, rel)
    if kind == "manifest-schema":
        errs = manifest_schema_errors(full(step["manifest"]))
        return "; ".join(errs) if errs else None
    if kind == "yaml-parse":
        try:
            import yaml
        except ImportError:
            return "PyYAML not installed (prerequisite missing)"
        try:
            with open(full(step["file"]), encoding="utf-8") as f:
                yaml.safe_load(f)
        except Exception as exc:  # yaml errors vary by version
            return f"yaml parse failed: {exc}"
        return None
    if kind == "python-compile":
        proc = subprocess.run(
            [sys.executable, "-m", "py_compile", full(step["source"])],
            capture_output=True, text=True)
        return None if proc.returncode == 0 else proc.stderr.strip()
    if kind in ("gcc-syntax", "gcc-run"):
        gcc = shutil.which("gcc")
        if not gcc:
            return "gcc not found (prerequisite missing)"
        for inc in step.get("includes", []):
            if not os.path.isdir(full(inc)):
                return f"include dir missing: {inc}"
        cmd = [gcc, "-Wall", "-Wextra"]
        cmd += [f"-I{full(i)}" for i in step.get("includes", [])]
        cmd += [f"-D{d}" for d in step.get("defines", [])]
        cmd += [full(s) for s in step["sources"]]
        if kind == "gcc-syntax":
            cmd.append("-fsyntax-only")
            proc = subprocess.run(cmd, capture_output=True, text=True)
            return None if proc.returncode == 0 else proc.stderr.strip()
        with tempfile.TemporaryDirectory() as tmp:
            exe = os.path.join(tmp, "seed_smoke")
            proc = subprocess.run(cmd + ["-o", exe],
                                  capture_output=True, text=True)
            if proc.returncode != 0:
                return f"build failed: {proc.stderr.strip()}"
            proc = subprocess.run([exe], capture_output=True, text=True,
                                  timeout=10)
            if proc.returncode != 0:
                return (f"smoke run rc={proc.returncode}: "
                        f"{proc.stdout.strip()} {proc.stderr.strip()}")
        return None
    if kind == "clang-wasm":
        clang = shutil.which("clang")
        if not clang:
            return "clang not found (prerequisite missing)"
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "seed.wasm")
            proc = subprocess.run(
                [clang, "--target=wasm32", "-nostdlib",
                 "-Wl,--no-entry", "-Wl,--export-all",
                 "-Wl,--allow-undefined", "-o", out,
                 full(step["source"])],
                capture_output=True, text=True)
            if proc.returncode != 0:
                return proc.stderr.strip()
            if os.path.getsize(out) == 0:
                return "wasm output empty"
        return None
    return f"unknown verify kind {kind!r}"


def check(root, index):
    errors = []
    seeds = index.get("seeds")
    if not isinstance(seeds, list):
        return ["index.seeds is not a list"]
    if not 10 <= len(seeds) <= 15:
        errors.append(f"seed count {len(seeds)} outside 10-15")
    names = [s.get("name") for s in seeds]
    if len(set(names)) != len(names):
        errors.append("duplicate seed names")
    runnable = 0
    for seed in seeds:
        name = seed.get("name", "<unnamed>")
        for key in ("name", "purpose", "type", "status"):
            if not seed.get(key):
                errors.append(f"{name}: missing {key}")
        if seed.get("type") not in TYPES:
            errors.append(f"{name}: unknown type {seed.get('type')!r}")
        status = seed.get("status")
        if status not in STATUSES:
            errors.append(f"{name}: unknown status {status!r}")
            continue
        if status == "planned":
            if seed.get("path") is not None:
                errors.append(f"{name}: planned seed must have path null")
        elif not seed.get("path") or not os.path.exists(
                os.path.join(root, seed["path"])):
            errors.append(f"{name}: path does not exist: "
                          f"{seed.get('path')!r}")
        verify = seed.get("verify") or []
        if status in ("runnable", "validated") and not verify:
            errors.append(f"{name}: {status} seed declares no verify")
        if status == "runnable":
            runnable += 1
            kinds = {step.get("kind") for step in verify}
            if "manifest-schema" not in kinds:
                errors.append(f"{name}: runnable requires a "
                              "manifest-schema verify")
            if not kinds & {"gcc-run", "clang-wasm"}:
                errors.append(f"{name}: runnable requires a build/run "
                              "verify (gcc-run or clang-wasm), "
                              f"got {sorted(k for k in kinds if k)}")
        for step in verify:
            err = run_verify(root, step)
            if err:
                errors.append(f"{name}: verify {step.get('kind')} "
                              f"failed: {err}")
            else:
                print(f"  ok {name}: {step.get('kind')}")
    if runnable < 3:
        errors.append(f"only {runnable} runnable seeds, need >= 3")
    return errors


def selftest(root):
    """Negative control: a doctored index must be rejected."""
    bad = {"seeds": [{"name": f"s{i}", "purpose": "x",
                      "type": "eapp-wasm", "status": "runnable",
                      "path": "catalog/seeds/does-not-exist",
                      "verify": [{"kind": "manifest-schema",
                                  "manifest": "nope.json"}]}
                     for i in range(10)]}
    errors = check(root, bad)
    joined = "\n".join(errors)
    assert "does not exist" in joined, joined
    assert "runnable requires a build/run" in joined, joined
    assert "duplicate" not in joined  # names s0..s9 are unique
    print(f"selftest ok: doctored index rejected with "
          f"{len(errors)} errors")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        selftest(args.root)
    index_path = os.path.join(args.root, "catalog/seeds/index.json")
    with open(index_path, encoding="utf-8") as f:
        index = json.load(f)
    errors = check(args.root, index)
    for err in errors:
        print(f"❌ [CATALOG] {err}")
    if errors:
        return 1
    seeds = index["seeds"]
    by_status = {}
    for s in seeds:
        by_status[s["status"]] = by_status.get(s["status"], 0) + 1
    print(f"✅ [CATALOG] {len(seeds)} seeds consistent "
          f"({by_status}); all declared verifies passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
