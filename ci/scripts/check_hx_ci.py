#!/usr/bin/env python3
"""hx (cautonwong/eureka) CI gate: mapping validate/gen/verify + sync/build.

Single source for point tables is hx + edge_point_mapping (scheme B).
This gate proves, with a real hx binary:
  1. `hx schema validate` on the iems mapping + all vendor profiles;
  2. `hx schema gen` output is byte-identical to the in-repo generated
     header, and `hx schema verify` agrees;
  3. manifest sync: a throwaway west/hx workspace whose manifest pins
     this repo at HEAD (served from a throwaway bare repo, so shallow
     detached CI checkouts work) syncs and writes hx.lock with the
     resolved 40-char commit;
  4. `hx build` drives a real EdgeC product build in that workspace
     (cmake configure + build of the dcu and iems executables, i.e.
     both product composition roots and their full link closures)
     and writes a success build record with artifact sha256 for
     both product binaries.

CI duration: the hx build re-configures in a throwaway workspace, so
it must not redo work the main CI build already covers. Web UI
(ENABLE_WEB_BUILD=OFF; npm ci + vite, already built by the main CI
build) and the test/fuzz targets stay out; compilation goes through
ccache when available (the arch-gates step runs after the main build
in the same job, so the cache is warm) and builds in parallel.

hx discovery: $EDGEC_HX, then <root>/.local/linux-x86_64/bin/hx, then
PATH. Missing hx is a loud warning locally and a hard failure when
EDGEC_REQUIRE_HX=1 (CI sets it after building hx from eureka). When
EDGEC_REQUIRE_HX=1, only $EDGEC_HX is accepted: no silent fallback to
a possibly stale .local/PATH binary.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

# Product executables the hx build must compile and record. Shrinking
# this back to a leaf library (e.g. edge_foundation) would silently
# stop proving hx can drive a real product build; the selftest pins it.
BUILD_TARGETS = ("dcu", "iems")
BUILD_ARTIFACTS = ("build-hx/products/dcu/bin/dcu",
                   "build-hx/products/iems/bin/iems")


def parse_build_record(record, artifacts=BUILD_ARTIFACTS):
    """Return {artifact path: sha256} from hx-build-record.yaml text.

    The record is the only evidence hx hashed the product binaries it
    built; a success status with a missing/empty/malformed sha256 must
    fail the gate instead of passing on the artifact path string alone.
    Raises ValueError on any defect (no artifacts section, an expected
    artifact absent or duplicated, sha256 missing or not 64 hex chars).
    """
    entries = []
    current = None
    in_artifacts = False
    for line in record.splitlines():
        if re.match(r"^artifacts:\s*$", line):
            in_artifacts = True
            continue
        if not in_artifacts:
            continue
        if re.match(r"^[A-Za-z0-9_-]+:", line):
            break  # next top-level key ends the artifacts list
        item = re.match(r"^\s*-\s*(.*)$", line)
        if item:
            current = {}
            entries.append(current)
            line = item.group(1)
            if not line:
                continue
        pair = re.match(r"^\s*([A-Za-z0-9_-]+):\s*(.*?)\s*$", line)
        if pair and current is not None:
            value = pair.group(2).strip("'\"")
            current[pair.group(1)] = value
    if not entries:
        raise ValueError("hx-build-record.yaml has no artifacts entries")
    hashes = {}
    for entry in entries:
        path = entry.get("path", "")
        if path in hashes:
            raise ValueError(f"duplicate artifact entry in build record: {path}")
        hashes[path] = entry.get("sha256", "")
    for artifact in artifacts:
        if artifact not in hashes:
            raise ValueError(f"build record missing artifact {artifact}")
        sha256 = hashes[artifact]
        if not re.fullmatch(r"[0-9a-f]{64}", sha256):
            raise ValueError(
                f"build record sha256 for {artifact} is missing or "
                f"malformed: {sha256!r}")
    return hashes


def build_command():
    ccache = shutil.which("ccache")
    launcher = (" -DCMAKE_C_COMPILER_LAUNCHER=ccache"
                " -DCMAKE_CXX_COMPILER_LAUNCHER=ccache") if ccache else ""
    return ("cmake -S . -B build-hx -DCMAKE_BUILD_TYPE=Release"
            " -DENABLE_WEB_BUILD=OFF" + launcher +
            " && cmake --build build-hx --parallel"
            " --target " + " ".join(BUILD_TARGETS))


def find_hx(root):
    cand = os.environ.get("EDGEC_HX")
    if cand and os.access(cand, os.X_OK):
        return cand
    if os.environ.get("EDGEC_REQUIRE_HX") == "1":
        # CI built a pinned hx and pointed EDGEC_HX at it; falling back
        # to .local/PATH here would silently test a stale binary.
        return None
    local = os.path.join(root, ".local", "linux-x86_64", "bin", "hx")
    if os.access(local, os.X_OK):
        return local
    return shutil.which("hx")


def run(cmd, cwd=None):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=cwd, text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    print(r.stdout, end="")
    return r.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=".")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    root = os.path.abspath(args.root)

    if args.selftest:
        # Negative: missing hx + REQUIRE must fail closed.
        env = dict(os.environ, EDGEC_HX="/nonexistent/hx",
                   EDGEC_REQUIRE_HX="1", PATH="/nonexistent")
        r = subprocess.run([sys.executable, os.path.abspath(__file__),
                            "--root", root], env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True)
        assert r.returncode != 0, "missing hx with REQUIRE must fail"
        print("check_hx_ci selftest: missing-hx fail-closed ok")
        # Negative: REQUIRE must not silently fall back to .local hx.
        with tempfile.TemporaryDirectory() as tmp:
            fake = os.path.join(tmp, ".local", "linux-x86_64", "bin", "hx")
            os.makedirs(os.path.dirname(fake))
            with open(fake, "w") as f:
                f.write("#!/bin/sh\nexit 0\n")
            os.chmod(fake, 0o755)
            saved = {k: os.environ.get(k)
                     for k in ("EDGEC_HX", "EDGEC_REQUIRE_HX")}
            try:
                os.environ.pop("EDGEC_HX", None)
                os.environ["EDGEC_REQUIRE_HX"] = "1"
                assert find_hx(tmp) is None, \
                    "REQUIRE must not fall back to .local hx"
                os.environ.pop("EDGEC_REQUIRE_HX", None)
                assert find_hx(tmp) == fake, \
                    "without REQUIRE, .local hx is the local fallback"
            finally:
                for k, v in saved.items():
                    if v is None:
                        os.environ.pop(k, None)
                    else:
                        os.environ[k] = v
        print("check_hx_ci selftest: REQUIRE no-.local-fallback ok")
        # The hx build must cover both product executables, not a
        # leaf target; artifacts must be the product binaries.
        assert set(BUILD_TARGETS) == {"dcu", "iems"}, BUILD_TARGETS
        assert {os.path.basename(a) for a in BUILD_ARTIFACTS} == \
            set(BUILD_TARGETS), BUILD_ARTIFACTS
        cmd = build_command()
        for t in BUILD_TARGETS:
            assert f"--target" in cmd and t in cmd.split(), cmd
        assert "edge_foundation" not in cmd, cmd
        print("check_hx_ci selftest: dcu+iems full-build targets ok")
        # Build-record sha256: a success record must carry a real
        # 64-hex hash per product artifact, not just the path string.
        # hx dump_yaml emits the list unindented under the key.
        good = ("status: success\n"
                "artifacts:\n"
                f"- path: {BUILD_ARTIFACTS[0]}\n"
                f"  sha256: {'a' * 64}\n"
                "  size: 123\n"
                f"- path: {BUILD_ARTIFACTS[1]}\n"
                f"  sha256: {'0123456789abcdef' * 4}\n"
                "  size: 456\n")
        hashes = parse_build_record(good)
        assert hashes[BUILD_ARTIFACTS[0]] == "a" * 64, hashes
        assert hashes[BUILD_ARTIFACTS[1]] == "0123456789abcdef" * 4, hashes
        bad_records = {
            "empty sha256": good.replace("a" * 64, ""),
            "missing sha256 key": good.replace(f"  sha256: {'a' * 64}\n", ""),
            "short sha256": good.replace("a" * 64, "abc123"),
            "non-hex sha256": good.replace("a" * 64, "g" * 64),
            "missing artifact": good.replace(BUILD_ARTIFACTS[1],
                                             "build-hx/products/iems/bin/nope"),
            "no artifacts section": "status: success\nartifacts: []\n",
            "duplicate artifact": good + f"  - path: {BUILD_ARTIFACTS[0]}\n"
                                         f"    sha256: {'b' * 64}\n",
        }
        for name, text in bad_records.items():
            try:
                parse_build_record(text)
            except ValueError:
                continue
            raise AssertionError(f"build record with {name} must be rejected")
        print("check_hx_ci selftest: build-record sha256 ok")
        return 0

    hx = find_hx(root)
    if not hx:
        print("WARNING: hx not found (EDGEC_HX/.local/PATH); "
              "edge_point_mapping NOT validated by hx in this run",
              file=sys.stderr)
        if os.environ.get("EDGEC_REQUIRE_HX") == "1":
            print("ERROR: EDGEC_REQUIRE_HX=1 but hx missing; "
                  "failing closed", file=sys.stderr)
            return 1
        return 0
    print(f"hx: {hx}")

    mapping = os.path.join(root, "targets/iems/mappings/iems_modbus_mapping.yaml")
    profiles_dir = os.path.join(root, "targets/iems/mappings/profiles")
    profiles = sorted(os.path.join(profiles_dir, f)
                      for f in os.listdir(profiles_dir) if f.endswith(".yaml"))
    if run([hx, "schema", "validate", mapping] + profiles):
        return 1

    with tempfile.TemporaryDirectory() as tmp:
        gen_dir = os.path.join(tmp, "gen")
        if run([hx, "schema", "gen", mapping, "-o", gen_dir]):
            return 1
        if run([hx, "schema", "verify", mapping, "-o", gen_dir]):
            return 1
        gen_h = os.path.join(gen_dir, "iems_modbus_mapping_gen.h")
        repo_h = os.path.join(
            root, "targets/iems/generated/iems_modbus_mapping_gen.h")
        with open(gen_h, "rb") as a, open(repo_h, "rb") as b:
            if a.read() != b.read():
                print("ERROR: hx gen output differs from in-repo header",
                      file=sys.stderr)
                return 1
        print("hx gen byte-identical to in-repo header")

        # Manifest sync + hx build minimal closed loop.
        head = subprocess.check_output(
            ["git", "-C", root, "rev-parse", "HEAD"], text=True).strip()
        # Serve HEAD from a throwaway bare repo: in CI the workspace
        # is a shallow detached checkout (PR merge commit), and
        # fetching that unadvertised SHA from file://<root> fails.
        # Fetching HEAD into a bare repo advertises it as a branch
        # tip; --depth=1 because the source may itself be shallow.
        src = os.path.join(tmp, "src.git")
        if run(["git", "init", "--quiet", "--bare", src]):
            return 1
        if run(["git", "-C", src, "fetch", "--quiet", "--depth=1",
                root, "HEAD:refs/heads/hx-gate"]):
            return 1
        ws = os.path.join(tmp, "ws")
        manifest_dir = os.path.join(ws, "manifest")
        os.makedirs(manifest_dir)
        with open(os.path.join(manifest_dir, "west.yml"), "w") as f:
            f.write(
                "manifest:\n"
                "  projects:\n"
                "    - name: EdgeC\n"
                f"      url: file://{src}\n"
                f"      revision: {head}\n"
                "      path: EdgeC\n"
                "  self:\n"
                "    path: manifest\n")
        if run([hx, "init", "-l", "manifest"], cwd=ws):
            return 1
        if run([hx, "sync"], cwd=ws):
            return 1
        lock = open(os.path.join(ws, "hx.lock")).read()
        assert head in lock, "hx.lock must record resolved HEAD commit"
        print("hx sync + hx.lock ok")
        # Full product build: configure + build dcu and iems.
        hx_build = [hx, "build", "--project", "EdgeC"]
        for artifact in BUILD_ARTIFACTS:
            hx_build += ["--artifact", artifact]
        hx_build += ["--", "sh", "-c", build_command()]
        if run(hx_build, cwd=ws):
            return 1
        record = open(os.path.join(ws, "hx-build-record.yaml")).read()
        assert "status: success" in record, record
        try:
            hashes = parse_build_record(record)
        except ValueError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 1
        for artifact in BUILD_ARTIFACTS:
            print(f"hx build record {artifact} sha256={hashes[artifact]}")
        print("hx build dcu+iems full-build closed loop ok")
    print("check_hx_ci: ALL PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
