#!/usr/bin/env python3
"""Validate catalog/seeds/index.json against the repo and run verifies.

Checks:
- index parses; 10-32 seeds; names unique; type/status in vocabulary
- every non-planned seed path exists; planned seeds must have path null
- every seed is "runnable"; runnable is a hard rule, not a label: it
  requires declaration evidence (manifest-schema for .eapp/sidecar
  seeds, profile-run semantic validation for profile/library seeds)
  AND real build/run evidence (gcc-run, clang-wasm, python-run,
  eapp-host-run against the fake host in catalog/eapp_harness.py, or
  ts-quickjs-run which strips main.ts and runs it on the embedded QuickJS
  script host).
  Profile seeds additionally execute profile-run cross-checks against
  the repo tree; yaml-parse/gcc-syntax alone never counts as runnable.
- every declared verify step passes: manifest-schema (ABI v1/v2 subset
  mirroring tests/test_app_manifest_schema.c -- the canonical
  validator remains the C one), gcc-syntax, gcc-run, clang-wasm,
  python-compile, python-run, yaml-parse, profile-run, eapp-host-run,
  ts-quickjs-run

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

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

TYPES = {"eapp-native", "eapp-wasm", "eapp-script", "sidecar", "algo-lib",
         "driver-lib", "product-profile", "device-profile",
         "product-example"}
STATUSES = {"runnable", "validated", "manifest-only", "planned"}
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
VERIFICATION_LEVELS = {"L0_MANIFEST", "L1_UNIT", "L2_SIM_E2E",
                       "L3_HIL", "L4_FIELD"}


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
    if m.get("execution_profile") == "script":
        if abi != 2:
            errors.append("script profile requires abi 2")
        if not SHA256_RE.match(str(m.get("entry_sha256", ""))):
            errors.append("script profile requires 64-hex entry_sha256")
        if m.get("language") not in ("ts", "js"):
            errors.append("script profile requires language ts or js")
        if not str(m.get("entry", "")).endswith(".js"):
            errors.append("script profile entry must be the stripped .js product")
    if m.get("language") == "ts" and m.get("execution_profile") != "script":
        errors.append("language ts requires execution_profile script")
    if "domain" in m:
        domain = m.get("domain")
        if not isinstance(domain, str) or not domain.strip():
            errors.append("domain must be a non-empty string")
    for field in ("protocols", "dependencies"):
        if field in m:
            values = m.get(field)
            if not isinstance(values, list) or not all(
                    isinstance(item, str) and item.strip()
                    for item in values):
                errors.append(
                    f"{field} must be an array of non-empty strings")
    if "verification_level" in m:
        level = m.get("verification_level")
        if not isinstance(level, str) or level not in VERIFICATION_LEVELS:
            errors.append(
                f"verification_level must be one of "
                f"{sorted(VERIFICATION_LEVELS)}, got {level!r}")
    egress = (m.get("capabilities") or {}).get("egress")
    if isinstance(egress, dict):
        for host in egress.get("hosts", []):
            if "*" in host:
                errors.append(f"wildcard egress host {host!r}")
    # Optional domain-pack metadata (domain-pack-spec-v1); validated only
    # when present so legacy manifests without these fields stay valid.
    protocols_known = {"modbus", "bacnet", "mqtt", "ocpp", "host-tags",
                       "dlt698", "dlms-cosem", "iec104", "opc-ua"}
    levels_known = {"L1_UNIT", "L2_SIM_E2E", "L3_HARDWARE"}
    if "domain" in m:
        domain = m.get("domain")
        if not isinstance(domain, str) or not re.fullmatch(
                r"[a-z][a-z0-9-]{0,30}", domain):
            errors.append(f"domain must match [a-z][a-z0-9-]{{0,30}}, "
                          f"got {domain!r}")
    if "protocols" in m:
        protocols = m.get("protocols")
        if not isinstance(protocols, list) or not protocols:
            errors.append("protocols must be a non-empty array")
        else:
            if len(protocols) > 8:
                errors.append("protocols lists too many entries")
            seen = set()
            for protocol in protocols:
                if not isinstance(protocol, str) or \
                        protocol not in protocols_known:
                    errors.append(f"protocols contains an invalid protocol "
                                  f"{protocol!r}")
                elif protocol in seen:
                    errors.append(f"protocols contains duplicate protocol "
                                  f"{protocol!r}")
                else:
                    seen.add(protocol)
    level = m.get("verification_level")
    if "verification_level" in m:
        if not isinstance(level, str) or level not in levels_known:
            errors.append(f"verification_level is invalid: {level!r}")
    evidence = m.get("verification_evidence")
    if "verification_evidence" in m:
        if not isinstance(evidence, str) or not 1 <= len(evidence) <= 159:
            errors.append("verification_evidence must be a 1..159 character "
                          "string")
    if level == "L3_HARDWARE" and not (isinstance(evidence, str) and evidence):
        errors.append("verification_level L3_HARDWARE requires "
                      "verification_evidence")
    return errors


def _load_yaml(path):
    try:
        import yaml
    except ImportError:
        return None, "PyYAML not installed (prerequisite missing)"
    try:
        with open(path, encoding="utf-8") as f:
            return yaml.safe_load(f), None
    except Exception as exc:
        return None, f"yaml parse failed: {exc}"


def profile_run_errors(root, step):
    """Semantic execution of a profile/library seed declaration.

    This is the non-.eapp analogue of manifest+run: the declaration is
    parsed, its fields are validated, and references are cross-checked
    against the repo tree.  A profile that only parses as YAML fails
    here if its semantics are broken.
    """
    kind = step.get("profile_kind")
    rel = step.get("file", "")
    path = os.path.join(root, rel)
    if not os.path.exists(path):
        return [f"profile file missing: {rel}"]
    if kind == "cmake-lib":
        with open(path, encoding="utf-8") as f:
            text = f.read()
        errors = []
        m = re.search(r"add_library\((\w+)\s+STATIC\s+([^)]+)\)", text)
        if not m:
            return ["no add_library(<name> STATIC ...) in CMakeLists"]
        base = os.path.dirname(path)
        for src in m.group(2).split():
            if not os.path.exists(os.path.join(base, src)):
                errors.append(f"library source missing: {src}")
        for inc in re.findall(r"\$\{CMAKE_SOURCE_DIR\}/([\w/.-]+)", text):
            if not os.path.isdir(os.path.join(root, inc)):
                errors.append(f"include dir missing: {inc}")
        return errors
    data, err = _load_yaml(path)
    if err:
        return [err]
    if not isinstance(data, dict):
        return ["profile is not a mapping"]
    errors = []
    if kind == "product":
        if data.get("schema_version") != 1:
            errors.append("product schema_version must be 1")
        product = data.get("product")
        if product != os.path.basename(os.path.dirname(rel)):
            errors.append(f"product {product!r} != directory name")
        for field in ("domains", "components", "infra"):
            values = data.get(field)
            if not isinstance(values, list) or not values:
                errors.append(f"{field} must be a non-empty list")
            elif len(values) != len(set(values)):
                errors.append(f"{field} has duplicates")
        budgets = data.get("budgets") or {}
        for key in ("main_c_max_lines", "rss_max_mib", "binary_max_kib"):
            if not isinstance(budgets.get(key), int) or budgets[key] <= 0:
                errors.append(f"budgets.{key} must be a positive int")
        features = data.get("features") or {}
        if features.get("app_platform") and \
                "app_governance" not in (data.get("domains") or []):
            errors.append("app_platform feature requires app_governance domain")
        if not data.get("runtime_profile"):
            errors.append("runtime_profile missing")
    elif kind == "device-mapping":
        if data.get("kind") != "edge_point_mapping":
            errors.append("kind must be edge_point_mapping")
        if data.get("schema_version") != 1:
            errors.append("schema_version must be 1")
        points = data.get("points") or []
        if not points:
            errors.append("points must be non-empty")
        handles, names = set(), set()
        widths = {"U16": 1, "I16": 1, "U32": 2, "I32": 2, "F32": 2,
                  "U64": 4, "I64": 4, "F64": 4}
        for point in points:
            if point.get("handle") in handles:
                errors.append(f"duplicate handle {point.get('handle')}")
            handles.add(point.get("handle"))
            if point.get("name") in names:
                errors.append(f"duplicate point name {point.get('name')}")
            names.add(point.get("name"))
            if point.get("access") not in ("RO", "RW", "WO"):
                errors.append(f"{point.get('name')}: bad access")
            if not point.get("scale"):
                errors.append(f"{point.get('name')}: scale must be non-zero")
            lo, hi = point.get("min"), point.get("max")
            if lo is not None and hi is not None and not lo < hi:
                errors.append(f"{point.get('name')}: min must be < max")
            addr = point.get("address") or {}
            if widths.get(addr.get("reg_type")) != addr.get("count"):
                errors.append(
                    f"{point.get('name')}: reg_type/count width mismatch")
            if not isinstance(addr.get("addr"), int) or addr["addr"] < 0:
                errors.append(f"{point.get('name')}: bad register addr")
    elif kind == "archetype":
        product = data.get("product") or {}
        if data.get("schema_version") != "2.0.0":
            errors.append("archetype schema_version must be 2.0.0")
        if not product.get("name") or not str(
                product.get("entry_point", "")).endswith("main.c"):
            errors.append("archetype product name/entry_point invalid")
        runtime = data.get("runtime") or {}
        for key in ("watchdog_sec", "memory_limit_mb"):
            if not isinstance(runtime.get(key), (int, float)) \
                    or runtime[key] <= 0:
                errors.append(f"runtime.{key} must be positive")
    elif kind == "extension":
        if not data.get("product"):
            errors.append("extension product missing")
        enabled = data.get("enabled_tags") or []
        if not enabled or len(enabled) != len(set(enabled)):
            errors.append("enabled_tags must be non-empty and unique")
        for tag in (data.get("overrides") or {}):
            if tag not in enabled:
                errors.append(f"override {tag} not in enabled_tags")
        for include in data.get("includes") or []:
            if not os.path.exists(os.path.join(root, include)):
                errors.append(f"include missing: {include}")
    elif kind == "driver-binding":
        if not data.get("driver") or data.get("protocol") != "modbus":
            errors.append("binding driver/protocol invalid")
        registers = data.get("registers") or []
        if not registers:
            errors.append("registers must be non-empty")
        seen = set()
        for reg in registers:
            if reg.get("tag_id") in seen:
                errors.append(f"duplicate tag_id {reg.get('tag_id')}")
            seen.add(reg.get("tag_id"))
            if not reg.get("scale"):
                errors.append(f"tag {reg.get('tag_id')}: scale non-zero req")
    else:
        return [f"unknown profile_kind {kind!r}"]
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
    if kind == "profile-run":
        errs = profile_run_errors(root, step)
        return "; ".join(errs) if errs else None
    if kind == "python-run":
        proc = subprocess.run(
            [sys.executable, full(step["source"])] + step.get("args", []),
            capture_output=True, text=True, cwd=root, timeout=120)
        if proc.returncode != 0:
            return (f"python-run rc={proc.returncode}: "
                    f"{proc.stdout.strip()} {proc.stderr.strip()}")
        want = step.get("expect_stdout_contains")
        if want and want not in proc.stdout:
            return f"python-run stdout missing {want!r}: {proc.stdout!r}"
        return None
    if kind == "eapp-host-run":
        try:
            import eapp_harness
        except ImportError as exc:
            return f"eapp_harness unavailable: {exc}"
        try:
            eapp_harness.run_scenario(os.path.abspath(root),
                                      step["scenario"])
        except Exception as exc:
            return f"eapp-host-run {step.get('scenario')}: {exc}"
        return None
    if kind == "ts-quickjs-run":
        try:
            import eapp_harness
        except ImportError as exc:
            return f"eapp_harness unavailable: {exc}"
        manifest = step.get("manifest")
        if not manifest:
            return "ts-quickjs-run requires a manifest path"
        try:
            eapp_harness.run_ts_quickjs(os.path.abspath(root), manifest)
        except Exception as exc:
            return f"ts-quickjs-run {manifest}: {exc}"
        return None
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
        cmd += step.get("libs", [])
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
    if not 10 <= len(seeds) <= 32:
        errors.append(f"seed count {len(seeds)} outside 10-32")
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
        if status != "runnable":
            errors.append(f"{name}: status must be runnable, "
                          f"got {status!r} (all seeds runnable)")
        if status == "runnable":
            runnable += 1
            kinds = {step.get("kind") for step in verify}
            if seed.get("type") in ("eapp-native", "eapp-wasm",
                                    "eapp-script", "sidecar"):
                if "manifest-schema" not in kinds:
                    errors.append(f"{name}: runnable .eapp/sidecar seed "
                                  "requires a manifest-schema verify")
            elif not kinds & {"manifest-schema", "profile-run"}:
                errors.append(f"{name}: runnable requires declaration "
                              "evidence (manifest-schema or profile-run)")
            if not kinds & {"gcc-run", "clang-wasm", "python-run",
                            "eapp-host-run", "ts-quickjs-run", "profile-run"}:
                errors.append(f"{name}: runnable requires a build/run "
                              "verify (gcc-run, clang-wasm, python-run, "
                              "eapp-host-run, ts-quickjs-run or profile-run), "
                              f"got {sorted(k for k in kinds if k)}")
            if seed.get("type") in ("product-profile", "device-profile") \
                    and "profile-run" not in kinds:
                errors.append(f"{name}: profile seed requires a "
                              "profile-run verify (real run validation)")
        for step in verify:
            err = run_verify(root, step)
            if err:
                errors.append(f"{name}: verify {step.get('kind')} "
                              f"failed: {err}")
            else:
                print(f"  ok {name}: {step.get('kind')}")
    if runnable != len(seeds):
        errors.append(f"only {runnable}/{len(seeds)} seeds runnable; "
                      "all seeds must be runnable")
    return errors


def selftest(root):
    """Negative control: a doctored index must be rejected."""
    bad = {"seeds": [{"name": f"s{i}", "purpose": "x",
                      "type": "eapp-wasm",
                      "status": "planned" if i == 0 else "runnable",
                      "path": None if i == 0
                      else "catalog/seeds/does-not-exist",
                      "verify": [{"kind": "manifest-schema",
                                  "manifest": "nope.json"}]}
                     for i in range(10)]}
    errors = check(root, bad)
    joined = "\n".join(errors)
    assert "does not exist" in joined, joined
    assert "runnable requires a build/run" in joined, joined
    assert "all seeds must be runnable" in joined, joined
    assert "duplicate" not in joined  # names s0..s9 are unique
    # Seed-count ceiling: 32 accepted (sprint wide-net raise from 16),
    # 33 rejected; the runnable evidence rules are unchanged.
    def _count_index(n):
        return {"seeds": [{"name": f"n{i}", "purpose": "x",
                           "type": "eapp-wasm", "status": "planned",
                           "path": None, "verify": []}
                          for i in range(n)]}
    at_limit = "\n".join(check(root, _count_index(32)))
    assert "seed count" not in at_limit, at_limit
    over_limit = "\n".join(check(root, _count_index(33)))
    assert "seed count 33 outside 10-32" in over_limit, over_limit
    # Fake ts-quickjs-run evidence (manifest hash not the stripped product)
    # must be rejected, not silently accepted.
    with tempfile.TemporaryDirectory() as tmp:
        copy_source = os.path.join(
            root, "examples", "extension_apps", "lang", "ts", "main.ts")
        with open(copy_source, encoding="utf-8") as handle:
            main_ts = handle.read()
        with open(os.path.join(tmp, "main.ts"), "w", encoding="utf-8") as handle:
            handle.write(main_ts)
        fake_manifest = {
            "abi": 2, "id": "fake-ts", "version": "1.0.0", "language": "ts",
            "execution_profile": "script", "entry": "main.js",
            "entry_sha256": "f" * 64, "limits": {"storage_kb": 16},
        }
        fake_path = os.path.join(tmp, "manifest.json")
        with open(fake_path, "w", encoding="utf-8") as handle:
            json.dump(fake_manifest, handle)
        assert manifest_schema_errors(fake_path) == [], \
            manifest_schema_errors(fake_path)
        bad_script = dict(fake_manifest, entry="main.ts")
        bad_script["entry_sha256"] = "f" * 64
        bad_path = os.path.join(tmp, "bad-manifest.json")
        with open(bad_path, "w", encoding="utf-8") as handle:
            json.dump(bad_script, handle)
        bad_errors = manifest_schema_errors(bad_path)
        assert any("stripped .js" in err for err in bad_errors), bad_errors
        no_hash = dict(fake_manifest)
        no_hash.pop("entry_sha256")
        no_hash_path = os.path.join(tmp, "no-hash-manifest.json")
        with open(no_hash_path, "w", encoding="utf-8") as handle:
            json.dump(no_hash, handle)
        hash_errors = manifest_schema_errors(no_hash_path)
        assert any("entry_sha256" in err for err in hash_errors), hash_errors
        fake_err = run_verify(root, {
            "kind": "ts-quickjs-run", "manifest": fake_path})
        assert fake_err and "entry_sha256" in fake_err, fake_err
        # Domain-pack fields: valid values pass, invalid types / unknown
        # verification_level are rejected when present.
        domain_ok = dict(fake_manifest, domain="manufacturing",
                         protocols=["opc-ua"],
                         verification_level="L2_SIM_E2E",
                         dependencies=["opcua-codec (not merged)"])
        domain_ok_path = os.path.join(tmp, "domain-ok.json")
        with open(domain_ok_path, "w", encoding="utf-8") as handle:
            json.dump(domain_ok, handle)
        assert manifest_schema_errors(domain_ok_path) == [], \
            manifest_schema_errors(domain_ok_path)
        domain_bad = dict(domain_ok, verification_level="L9_FIELD")
        domain_bad_path = os.path.join(tmp, "domain-bad.json")
        with open(domain_bad_path, "w", encoding="utf-8") as handle:
            json.dump(domain_bad, handle)
        domain_errors = manifest_schema_errors(domain_bad_path)
        assert any("verification_level" in err for err in domain_errors), \
            domain_errors
    print(f"selftest ok: doctored index + script profile schema + forged "
          f"ts-quickjs-run evidence rejected with {len(errors)} index errors")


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
