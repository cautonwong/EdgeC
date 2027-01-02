#!/usr/bin/env python3
"""check_package_contents.py - FW100-4 release package content gate.

Validates the CPack TGZ and DEB artifacts end to end:
  * runtime private shared libraries are bundled with their SONAME symlink
    chains and every installed ELF resolves its dependencies (env -i ldd on a
    matching host, static RPATH/DT_NEEDED resolution for cross-built packages);
  * the three shipped systemd units and their default /etc/edgec configs are
    present, ExecStart/config paths exist inside the package, and the Go-only
    edge-webd@.service unit is not shipped without a binary;
  * LICENSE, NOTICE, third-party licenses and SPDX/CycloneDX SBOM are present;
  * sysusers/tmpfiles and Debian control metadata (Depends, conffiles,
    guarded postinst/postrm) are well-formed.

Usage:
    check_package_contents.py --root . --build build
    check_package_contents.py --tgz <pkg.tar.gz> --deb <pkg.deb> [--local-lib-dir DIR]
    check_package_contents.py --selftest
"""

import argparse
import glob
import json
import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile

PREFIX = "[PACKAGE_CONTENT]"
REQUIRED_UNITS = (
    "usr/lib/systemd/system/edge-iems.service",
    "usr/lib/systemd/system/edge-dcu.service",
    "usr/lib/systemd/system/edgeos-launcher.service",
    "usr/lib/systemd/system/edgeos-launcher-helper.service",
)
FORBIDDEN_UNITS = ("usr/lib/systemd/system/edge-webd@.service",)
REQUIRED_DOCS = (
    "usr/share/doc/edgec/LICENSE",
    "usr/share/doc/edgec/NOTICE",
    "usr/share/doc/edgec/README.md",
    "usr/share/doc/edgec/sbom.spdx.json",
    "usr/share/doc/edgec/sbom.cyclonedx.json",
    "usr/share/doc/edgec/third-party/open62541/LICENSE",
    "usr/share/doc/edgec/third-party/open62541/LICENSE-CC0",
)
REQUIRED_CONFIGS = (
    "etc/edgec/iems.json",
    "etc/edgec/dcu.json",
    "etc/edgec/zlog.conf",
    "etc/edgeos/launcher-peers.conf",
    "etc/edgeos/README.md",
)
REQUIRED_META = (
    "usr/lib/sysusers.d/edgec.conf",
    "usr/lib/tmpfiles.d/edgec.conf",
)
PRODUCT_CONFIG_KEYS = {
    "db_path", "data_dir", "shm_name", "wal_path", "snap_path",
    "mqtt_broker", "north_sock", "ui_sock", "config_dir", "alarm_lang",
    "log_conf",
}
PRODUCT_CONFIG_LIMIT = 512
SYSTEM_SONAME_RE = re.compile(
    r"^(?:libc\.so\.6|libm\.so\.6|libdl\.so\.2|libpthread\.so\.0|librt\.so\.1|"
    r"libssl\.so\.3|libcrypto\.so\.3|ld-linux-[^/]+\.so\.\d+)$"
)


def fail_list(failures, label):
    if failures:
        print(f"❌ {PREFIX} FAIL {label}: {len(failures)} violation(s)")
        for item in failures:
            print(f"  - {item}")
        return 1
    print(f"✅ {PREFIX} PASS {label}")
    return 0


def _read_text(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def _rel_path(root, relative):
    return os.path.join(root, *relative.split("/"))


def _is_elf(path):
    try:
        with open(path, "rb") as handle:
            return handle.read(4) == b"\x7fELF"
    except OSError:
        return False


def _run(cmd, env=None):
    return subprocess.run(
        cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)


def _normalize_arch(name):
    name = name.strip().lower()
    if name in ("x86_64", "amd64", "x86-64"):
        return "x86_64"
    if name in ("aarch64", "arm64"):
        return "aarch64"
    return name


def _elf_arch(path):
    proc = _run(["readelf", "-h", path])
    if proc.returncode != 0:
        return None
    match = re.search(r"^\s*Machine:\s+(.+?)\s*$", proc.stdout, re.MULTILINE)
    if not match:
        return None
    machine = match.group(1)
    if "X86-64" in machine or "x86-64" in machine.lower():
        return "x86_64"
    if "AArch64" in machine or "aarch64" in machine.lower():
        return "aarch64"
    return machine


def _elf_dynamic(path):
    proc = _run(["readelf", "-d", path])
    if proc.returncode != 0:
        raise RuntimeError(f"readelf -d failed for {path}: {proc.stderr.strip()}")
    needed = []
    rpaths = []
    for line in proc.stdout.splitlines():
        if "(NEEDED)" in line and "[" in line and "]" in line:
            needed.append(line.split("[", 1)[1].split("]", 1)[0])
        if "(RPATH)" in line or "(RUNPATH)" in line:
            if "[" in line and "]" in line:
                value = line.split("[", 1)[1].split("]", 1)[0]
                rpaths.extend(part for part in value.split(":") if part)
    return needed, rpaths


def _find_elfs(root):
    found = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for name in sorted(filenames):
            path = os.path.join(dirpath, name)
            if os.path.islink(path) or not os.path.isfile(path):
                continue
            if _is_elf(path):
                found.append(path)
    return found


def _inside(root, path):
    root_real = os.path.realpath(root)
    target = os.path.realpath(path)
    try:
        return os.path.commonpath([root_real, target]) == root_real
    except ValueError:
        return False


def _parse_unit(path):
    values = {}
    for raw in _read_text(path).splitlines():
        line = raw.strip()
        if not line or line.startswith(("#", ";", "[")):
            continue
        if "=" not in line:
            continue
        key, value = line.split("=", 1)
        values[key.strip()] = value.strip()
    return values


def _check_configs(root, failures, label):
    for relative in REQUIRED_CONFIGS:
        path = _rel_path(root, relative)
        if not os.path.isfile(path):
            failures.append(f"{label}: missing default config {relative}")
            continue
        if relative.endswith(".json"):
            try:
                data = json.loads(_read_text(path))
            except ValueError as exc:
                failures.append(f"{label}: {relative} is not valid JSON: {exc}")
                continue
            if not isinstance(data, dict):
                failures.append(f"{label}: {relative} root must be a JSON object")
                continue
            for key, value in data.items():
                if key not in PRODUCT_CONFIG_KEYS:
                    failures.append(f"{label}: {relative} has unknown key {key!r}")
                elif not isinstance(value, str):
                    failures.append(f"{label}: {relative} key {key!r} must be a string")
                elif len(value) >= PRODUCT_CONFIG_LIMIT:
                    failures.append(f"{label}: {relative} key {key!r} is too long")
        elif relative.endswith("launcher-peers.conf"):
            for lineno, raw in enumerate(_read_text(path).splitlines(), 1):
                line = raw.split("#", 1)[0].strip()
                if not line:
                    continue
                if not re.fullmatch(r"[0-9]+", line) or int(line) > 0xFFFFFFFF:
                    failures.append(
                        f"{label}: {relative}:{lineno}: expected numeric UID, got {line!r}")
        elif relative.endswith("README.md"):
            if "launcher-ed25519.pub" not in _read_text(path):
                failures.append(
                    f"{label}: {relative} does not document launcher-ed25519.pub injection")
    if os.path.lexists(_rel_path(root, "etc/edgeos/launcher-ed25519.pub")):
        failures.append(
            f"{label}: etc/edgeos/launcher-ed25519.pub must not be shipped "
            "(operator-injected key material)")
    for relative in REQUIRED_META:
        path = _rel_path(root, relative)
        if not os.path.isfile(path):
            failures.append(f"{label}: missing {relative}")
    sysusers = _rel_path(root, "usr/lib/sysusers.d/edgec.conf")
    if os.path.isfile(sysusers):
        text = _read_text(sysusers)
        for needle in ("edge-iems", "edge-dcu", "edgec", "edge-launcher"):
            if needle not in text:
                failures.append(f"{label}: sysusers config is missing {needle}")
    tmpfiles = _rel_path(root, "usr/lib/tmpfiles.d/edgec.conf")
    if os.path.isfile(tmpfiles):
        text = _read_text(tmpfiles)
        for needle in ("/var/lib/edgec", "/var/edgeos/apps"):
            if needle not in text:
                failures.append(f"{label}: tmpfiles config is missing {needle}")


def _check_docs(root, failures, label):
    for relative in REQUIRED_DOCS:
        path = _rel_path(root, relative)
        if not os.path.isfile(path) or os.path.getsize(path) == 0:
            failures.append(f"{label}: missing or empty {relative}")
    license_path = _rel_path(root, "usr/share/doc/edgec/LICENSE")
    if os.path.isfile(license_path) and "Apache License" not in _read_text(license_path):
        failures.append(f"{label}: LICENSE is not the expected Apache License text")
    spdx_path = _rel_path(root, "usr/share/doc/edgec/sbom.spdx.json")
    if os.path.isfile(spdx_path):
        try:
            spdx = json.loads(_read_text(spdx_path))
            if not str(spdx.get("spdxVersion", "")).startswith("SPDX-"):
                failures.append(f"{label}: sbom.spdx.json has no SPDX version")
            packages = spdx.get("packages", [])
            root_pkg = next((p for p in packages if p.get("name") == "EdgeC"), None)
            if not root_pkg or root_pkg.get("licenseDeclared") != "Apache-2.0":
                failures.append(
                    f"{label}: sbom.spdx.json root EdgeC package is not Apache-2.0")
            if len(packages) < 2:
                failures.append(f"{label}: sbom.spdx.json lists no third-party packages")
        except (ValueError, AttributeError) as exc:
            failures.append(f"{label}: sbom.spdx.json is invalid: {exc}")
    cdx_path = _rel_path(root, "usr/share/doc/edgec/sbom.cyclonedx.json")
    if os.path.isfile(cdx_path):
        try:
            cdx = json.loads(_read_text(cdx_path))
            if cdx.get("bomFormat") != "CycloneDX":
                failures.append(f"{label}: sbom.cyclonedx.json bomFormat is not CycloneDX")
            if not cdx.get("components"):
                failures.append(f"{label}: sbom.cyclonedx.json has no components")
            root_component = (cdx.get("metadata") or {}).get("component") or {}
            if root_component.get("name") != "EdgeC":
                failures.append(f"{label}: sbom.cyclonedx.json root component is not EdgeC")
        except (ValueError, AttributeError) as exc:
            failures.append(f"{label}: sbom.cyclonedx.json is invalid: {exc}")


def _check_units(root, failures, label):
    for relative in FORBIDDEN_UNITS:
        if os.path.lexists(_rel_path(root, relative)):
            failures.append(
                f"{label}: {relative} must not be shipped "
                "(no /usr/bin/edge-webd binary is built or installed)")
    for relative in REQUIRED_UNITS:
        path = _rel_path(root, relative)
        if not os.path.isfile(path):
            failures.append(f"{label}: missing systemd unit {relative}")
            continue
        values = _parse_unit(path)
        exec_start = values.get("ExecStart", "")
        if not exec_start:
            failures.append(f"{label}: {relative} has no ExecStart")
            continue
        try:
            tokens = shlex.split(exec_start)
        except ValueError:
            tokens = exec_start.split()
        if not tokens:
            failures.append(f"{label}: {relative} has empty ExecStart")
            continue
        executable = tokens[0]
        if not executable.startswith("/"):
            failures.append(f"{label}: {relative} ExecStart is not absolute: {executable}")
        else:
            exe_path = _rel_path(root, executable.lstrip("/"))
            if not os.path.isfile(exe_path) or not os.access(exe_path, os.X_OK):
                failures.append(
                    f"{label}: {relative} ExecStart path does not exist in package: "
                    f"{executable}")
        for index, token in enumerate(tokens):
            if token in ("--config", "--peers-file") and index + 1 < len(tokens):
                config_path = tokens[index + 1]
                if not config_path.startswith("/"):
                    failures.append(
                        f"{label}: {relative} {token} path is not absolute: {config_path}")
                elif not os.path.isfile(_rel_path(root, config_path.lstrip("/"))):
                    failures.append(
                        f"{label}: {relative} {token} path is missing in package: "
                        f"{config_path}")
            elif token.startswith("--config=") or token.startswith("--peers-file="):
                config_path = token.split("=", 1)[1]
                if not os.path.isfile(_rel_path(root, config_path.lstrip("/"))):
                    failures.append(
                        f"{label}: {relative} path is missing in package: {config_path}")
        documentation = values.get("Documentation", "")
        for entry in documentation.split():
            if entry.startswith("file://"):
                doc_path = entry[len("file://"):]
                if not os.path.isfile(_rel_path(root, doc_path.lstrip("/"))):
                    failures.append(
                        f"{label}: {relative} Documentation file is missing: {doc_path}")


def _check_rpaths(elf_path, rel, rpaths, failures, label):
    if rel.startswith("usr/bin/"):
        expected = "$ORIGIN/../lib"
    elif rel.startswith("usr/libexec/edgeos/"):
        expected = "$ORIGIN/../../lib"
    else:
        expected = None
    for rpath in rpaths:
        for part in rpath.split(":"):
            if part.startswith("/") or ".local" in part:
                failures.append(
                    f"{label}: {rel} has non-relocatable RPATH/RUNPATH entry {part!r}")
    if expected and expected not in rpaths:
        failures.append(
            f"{label}: {rel} RPATH/RUNPATH {rpaths!r} does not contain {expected}")


def _check_elfs(root, local_lib_dir, label, failures):
    elfs = _find_elfs(root)
    if not elfs:
        failures.append(f"{label}: no installed ELF binaries found")
        return None
    arch = _elf_arch(elfs[0])
    if arch is None:
        failures.append(f"{label}: cannot determine ELF architecture of {elfs[0]}")
        return None
    private_needed = set()
    bundled_lib_entries = {}
    host_arch = _normalize_arch(platform.machine())
    native = host_arch == arch
    ldd_path = shutil.which("ldd") if native else None
    if native and not ldd_path:
        failures.append(f"{label}: ldd is required to verify native ELF dependencies")

    for path in elfs:
        rel = os.path.relpath(path, root).replace(os.sep, "/")
        file_arch = _elf_arch(path)
        if file_arch != arch:
            failures.append(
                f"{label}: {rel} architecture {file_arch} does not match package {arch}")
        try:
            needed, rpaths = _elf_dynamic(path)
        except RuntimeError as exc:
            failures.append(f"{label}: {exc}")
            continue
        _check_rpaths(path, rel, rpaths, failures, label)
        for name in needed:
            local_entry = os.path.join(local_lib_dir, name)
            if os.path.lexists(local_entry):
                private_needed.add(name)
                bundled = os.path.join(root, "usr", "lib", name)
                if not os.path.lexists(bundled):
                    failures.append(
                        f"{label}: missing runtime shared library {name} "
                        f"(needed by {rel})")
                    continue
                bundled_lib_entries[name] = bundled
                if os.path.islink(local_entry) and not os.path.islink(bundled):
                    failures.append(
                        f"{label}: usr/lib/{name} was dereferenced instead of "
                        "preserving the SONAME symlink chain")
                elif os.path.islink(local_entry):
                    source_real = os.path.basename(os.path.realpath(local_entry))
                    package_real = os.path.basename(os.path.realpath(bundled))
                    if source_real != package_real:
                        failures.append(
                            f"{label}: usr/lib/{name} resolves to {package_real}, "
                            f"expected {source_real} from the local prefix chain")
                real = os.path.realpath(bundled)
                if not _inside(root, real):
                    failures.append(
                        f"{label}: usr/lib/{name} resolves outside the package: {real}")
                elif not os.path.isfile(real):
                    failures.append(f"{label}: usr/lib/{name} is a dangling symlink")
                elif (os.stat(real).st_mode & 0o444) != 0o444:
                    failures.append(f"{label}: usr/lib/{name} is not world-readable")
            elif not native and not SYSTEM_SONAME_RE.match(name):
                failures.append(
                    f"{label}: {rel} needs unexpected non-private library {name} "
                    "(cross-arch package has no static allowlist entry)")

    # Native packages: ldd proves the loader resolves every NEEDED entry from
    # inside the extracted package (private libs) or the declared system libs.
    if native and ldd_path:
        for path in elfs:
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            proc = _run(["env", "-i", ldd_path, path])
            output = proc.stdout + proc.stderr
            if proc.returncode != 0:
                failures.append(f"{label}: ldd failed for {rel}: {proc.stderr.strip()}")
                continue
            if "not found" in output:
                bad = [line.strip() for line in output.splitlines() if "not found" in line]
                failures.append(f"{label}: ldd unresolved dependency for {rel}: {bad}")
            for line in output.splitlines():
                if "=>" not in line:
                    continue
                left, right = line.split("=>", 1)
                libname = left.strip()
                if libname not in private_needed:
                    continue
                target = right.strip().split(" (", 1)[0].strip()
                if not target.startswith("/") or not _inside(root, target):
                    failures.append(
                        f"{label}: {rel} resolved private library {libname} outside "
                        f"the package: {target or '<missing>'}")
    elif not native:
        print(f"ℹ️  {PREFIX} {label}: cross-arch package ({arch}); used static "
              "RPATH/DT_NEEDED resolution instead of host ldd")
    return {"arch": arch, "private": sorted(private_needed),
            "elf_count": len(elfs), "native": native}


def _check_deb_control(deb_path, expected_deb_arch, failures, label):
    proc = _run(["dpkg-deb", "-f", deb_path, "Package"])
    if proc.returncode != 0:
        failures.append(f"{label}: dpkg-deb failed: {proc.stderr.strip()}")
        return
    fields = {}
    for field in ("Package", "Version", "Architecture", "Depends"):
        result = _run(["dpkg-deb", "-f", deb_path, field])
        if result.returncode != 0:
            failures.append(f"{label}: cannot read DEB field {field}: {result.stderr.strip()}")
            return
        fields[field] = result.stdout.strip()
    if fields["Architecture"] != expected_deb_arch:
        failures.append(
            f"{label}: DEB Architecture={fields['Architecture']}, expected {expected_deb_arch}")
    depends = fields["Depends"]
    alternatives = []
    for group in depends.split(","):
        alternatives.append({alt.strip().split()[0] for alt in group.split("|") if alt.strip()})
    if not any("libc6" in group for group in alternatives):
        failures.append(f"{label}: DEB Depends is missing libc6: {depends!r}")
    if not any(group & {"libssl3", "libssl3t64"} for group in alternatives):
        failures.append(f"{label}: DEB Depends is missing libssl3: {depends!r}")
    for private in ("libzlog", "libddsc", "libuv"):
        if private in depends:
            failures.append(
                f"{label}: DEB Depends must not list bundled private library {private}")
    with tempfile.TemporaryDirectory(prefix="edgec-deb-control-") as control_dir:
        proc = _run(["dpkg-deb", "-e", deb_path, control_dir])
        if proc.returncode != 0:
            failures.append(f"{label}: dpkg-deb -e failed: {proc.stderr.strip()}")
            return
        postinst = os.path.join(control_dir, "postinst")
        if not os.path.isfile(postinst):
            failures.append(f"{label}: DEB control archive has no postinst")
        else:
            text = _read_text(postinst)
            for needle in ("systemd-sysusers", "systemd-tmpfiles", "daemon-reload"):
                if needle not in text:
                    failures.append(f"{label}: DEB postinst is missing guarded {needle}")
            if not os.access(postinst, os.X_OK):
                failures.append(f"{label}: DEB postinst is not executable")
        conffiles = os.path.join(control_dir, "conffiles")
        if not os.path.isfile(conffiles):
            failures.append(f"{label}: DEB control archive has no conffiles")
        else:
            listed = {line.strip() for line in _read_text(conffiles).splitlines() if line.strip()}
            for required in ("/etc/edgec/iems.json", "/etc/edgec/dcu.json",
                             "/etc/edgec/zlog.conf", "/etc/edgeos/launcher-peers.conf"):
                if required not in listed:
                    failures.append(f"{label}: DEB conffiles is missing {required}")


def check_extracted_root(root, expected_arch, local_lib_dir, label, failures):
    if os.path.isdir(os.path.join(root, "usr", "etc")):
        failures.append(
            f"{label}: configuration landed under usr/etc instead of /etc")
    if not os.path.isdir(os.path.join(root, "etc", "edgec")):
        failures.append(f"{label}: etc/edgec is missing from the package root")
    _check_configs(root, failures, label)
    _check_docs(root, failures, label)
    _check_units(root, failures, label)
    info = _check_elfs(root, local_lib_dir, label, failures)
    if info is not None:
        if expected_arch and info["arch"] != expected_arch:
            failures.append(
                f"{label}: package architecture {expected_arch} does not match "
                f"installed ELF architecture {info['arch']}")
        if not info["private"]:
            failures.append(
                f"{label}: no private .local shared library was bundled; expected "
                "at least one DT_NEEDED dependency from .local/<platform>/lib")
    return info


def _extract_tgz(tgz_path, target_dir):
    with tarfile.open(tgz_path, "r:gz") as archive:
        try:
            archive.extractall(target_dir, filter="data")
        except TypeError:
            archive.extractall(target_dir)
    entries = sorted(os.listdir(target_dir))
    if len(entries) == 1 and os.path.isdir(os.path.join(target_dir, entries[0])):
        return os.path.join(target_dir, entries[0])
    return target_dir


def _package_arch_hint(name):
    for candidate in ("aarch64", "x86_64"):
        if candidate in name:
            return candidate
    return None


def _deb_arch(expected_arch):
    return {"x86_64": "amd64", "aarch64": "arm64"}.get(expected_arch)


def check_tgz(tgz_path, repo_root, local_lib_override, failures):
    label = f"TGZ:{os.path.basename(tgz_path)}"
    hint = _package_arch_hint(os.path.basename(tgz_path))
    local_lib_dir = local_lib_override
    if local_lib_dir is None:
        if not hint:
            failures.append(f"{label}: cannot infer package architecture from file name")
            return
        local_lib_dir = os.path.join(repo_root, ".local", f"linux-{hint}", "lib")
    if not os.path.isdir(local_lib_dir):
        failures.append(f"{label}: local library dir does not exist: {local_lib_dir}")
        return
    with tempfile.TemporaryDirectory(prefix="edgec-pkg-tgz-") as tmp:
        try:
            root = _extract_tgz(tgz_path, tmp)
        except (OSError, tarfile.TarError) as exc:
            failures.append(f"{label}: cannot extract TGZ: {exc}")
            return
        check_extracted_root(root, hint, local_lib_dir, label, failures)


def check_deb(deb_path, repo_root, local_lib_override, failures):
    label = f"DEB:{os.path.basename(deb_path)}"
    if not shutil.which("dpkg-deb"):
        failures.append(f"{label}: dpkg-deb is required to inspect DEB packages")
        return
    arch_proc = _run(["dpkg-deb", "-f", deb_path, "Architecture"])
    deb_arch = arch_proc.stdout.strip()
    hint = {"amd64": "x86_64", "arm64": "aarch64"}.get(deb_arch)
    if arch_proc.returncode != 0 or not hint:
        failures.append(
            f"{label}: unsupported or unreadable DEB Architecture: {deb_arch!r}")
        return
    local_lib_dir = local_lib_override
    if local_lib_dir is None:
        local_lib_dir = os.path.join(repo_root, ".local", f"linux-{hint}", "lib")
    if not os.path.isdir(local_lib_dir):
        failures.append(f"{label}: local library dir does not exist: {local_lib_dir}")
        return
    _check_deb_control(deb_path, _deb_arch(hint), failures, label)
    with tempfile.TemporaryDirectory(prefix="edgec-pkg-deb-") as tmp:
        proc = _run(["dpkg-deb", "-x", deb_path, tmp])
        if proc.returncode != 0:
            failures.append(f"{label}: dpkg-deb -x failed: {proc.stderr.strip()}")
            return
        check_extracted_root(tmp, hint, local_lib_dir, label, failures)


def _discover_packages(build_dir):
    tgz = sorted(glob.glob(os.path.join(build_dir, "EdgeOS-*.tar.gz")))
    deb = sorted(glob.glob(os.path.join(build_dir, "EdgeOS-*.deb")))
    return tgz, deb


def main():
    parser = argparse.ArgumentParser(description="Check EdgeC TGZ/DEB package contents")
    parser.add_argument("--root", default=".", help="Repository root")
    parser.add_argument("--build", help="Build directory containing EdgeOS-*.tar.gz/.deb")
    parser.add_argument("--tgz", help="Explicit TGZ package path")
    parser.add_argument("--deb", help="Explicit DEB package path")
    parser.add_argument("--local-lib-dir",
                        help="Override .local/<platform>/lib (used by selftest)")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()

    if args.selftest:
        return selftest()

    repo_root = os.path.abspath(args.root)
    packages_tgz = []
    packages_deb = []
    if args.build:
        loaded_tgz, loaded_deb = _discover_packages(os.path.abspath(args.build))
        packages_tgz.extend(loaded_tgz)
        packages_deb.extend(loaded_deb)
    if args.tgz:
        packages_tgz.append(os.path.abspath(args.tgz))
    if args.deb:
        packages_deb.append(os.path.abspath(args.deb))
    if not packages_tgz and not packages_deb:
        parser.error("--build, --tgz, --deb or --selftest is required")
    if args.build and (len(packages_tgz) != 1 or len(packages_deb) != 1):
        print(f"❌ {PREFIX} FAIL: expected exactly one TGZ and one DEB in "
              f"{args.build}, found {len(packages_tgz)} TGZ / {len(packages_deb)} DEB")
        return 1

    failures = []
    for tgz_path in packages_tgz:
        check_tgz(tgz_path, repo_root, args.local_lib_dir, failures)
    for deb_path in packages_deb:
        check_deb(deb_path, repo_root, args.local_lib_dir, failures)
    return fail_list(failures, "packages")


# ---------------------------------------------------------------------------
# Self-test (negative fixtures: missing lib/unit/LICENSE/ExecStart target)
# ---------------------------------------------------------------------------

PROBE_SOURCE = r"""
int edgec_probe_value(void);
int main(void) { return edgec_probe_value() == 7 ? 0 : 1; }
"""

LIB_SOURCE = r"""
int edgec_probe_value(void) { return 7; }
"""


def _write(path, content, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(content)
    os.chmod(path, mode)


def _build_selftest_tree(base, repo_root, host_arch, probes, local_lib):
    root = os.path.join(base, "root")
    os.makedirs(os.path.join(root, "usr/bin"), exist_ok=True)
    shutil.copyfile(probes["bin"], os.path.join(root, "usr/bin/iems"))
    os.chmod(os.path.join(root, "usr/bin/iems"), 0o755)
    shutil.copyfile(probes["bin"], os.path.join(root, "usr/bin/dcu"))
    os.chmod(os.path.join(root, "usr/bin/dcu"), 0o755)
    os.makedirs(os.path.join(root, "usr/libexec/edgeos"), exist_ok=True)
    shutil.copyfile(probes["libexec"],
                    os.path.join(root, "usr/libexec/edgeos/edgeos-launcher"))
    os.chmod(os.path.join(root, "usr/libexec/edgeos/edgeos-launcher"), 0o755)
    shutil.copyfile(probes["libexec"],
                    os.path.join(root, "usr/libexec/edgeos/edgeos-launcher-helper"))
    os.chmod(os.path.join(root, "usr/libexec/edgeos/edgeos-launcher-helper"), 0o755)

    lib_dir = os.path.join(root, "usr/lib")
    os.makedirs(lib_dir, exist_ok=True)
    shutil.copyfile(os.path.join(local_lib, "libedgecprobe.so.1.0.0"),
                    os.path.join(lib_dir, "libedgecprobe.so.1.0.0"))
    os.chmod(os.path.join(lib_dir, "libedgecprobe.so.1.0.0"), 0o644)
    os.symlink("libedgecprobe.so.1.0.0", os.path.join(lib_dir, "libedgecprobe.so.1"))

    _write(os.path.join(root, "usr/lib/systemd/system/edge-iems.service"),
           "[Service]\nExecStart=/usr/bin/iems --config /etc/edgec/iems.json\n"
           "Documentation=file:///usr/share/doc/edgec/README.md\n")
    _write(os.path.join(root, "usr/lib/systemd/system/edge-dcu.service"),
           "[Service]\nExecStart=/usr/bin/dcu --config /etc/edgec/dcu.json\n"
           "Documentation=file:///usr/share/doc/edgec/README.md\n")
    _write(os.path.join(root, "usr/lib/systemd/system/edgeos-launcher.service"),
           "[Service]\nExecStart=/usr/libexec/edgeos/edgeos-launcher "
           "--peers-file /etc/edgeos/launcher-peers.conf "
           "--pubkey /etc/edgeos/launcher-ed25519.pub\n"
           "Documentation=file:///usr/share/doc/edgec/README.md\n")
    _write(os.path.join(root, "usr/lib/systemd/system/edgeos-launcher-helper.service"),
           "[Service]\nExecStart=/usr/libexec/edgeos/edgeos-launcher-helper "
           "--socket /run/edgeos-helper/helper.sock --require-root\n"
           "Documentation=file:///usr/share/doc/edgec/README.md\n")
    _write(os.path.join(root, "etc/edgec/iems.json"),
           '{"db_path": "/var/lib/edgec/iems.db", "log_conf": "/etc/edgec/zlog.conf"}\n')
    _write(os.path.join(root, "etc/edgec/dcu.json"),
           '{"db_path": "/var/lib/edgec/dcu_runtime.db"}\n')
    _write(os.path.join(root, "etc/edgec/zlog.conf"), "[global]\n")
    _write(os.path.join(root, "etc/edgeos/launcher-peers.conf"), "# empty allowlist\n")
    _write(os.path.join(root, "etc/edgeos/README.md"),
           "Inject /etc/edgeos/launcher-ed25519.pub from the deployment key.\n")

    for relative in ("LICENSE", "NOTICE", "README.md",
                     "third-party/open62541/LICENSE",
                     "third-party/open62541/LICENSE-CC0"):
        source = os.path.join(repo_root, relative)
        target = os.path.join(root, "usr/share/doc/edgec", relative)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        if os.path.isfile(source):
            shutil.copyfile(source, target)
        else:
            _write(target, relative + "\n")
    _write(os.path.join(root, "usr/share/doc/edgec/sbom.spdx.json"),
           json.dumps({
               "spdxVersion": "SPDX-2.3",
               "SPDXID": "SPDXRef-DOCUMENT",
               "name": "EdgeC",
               "packages": [
                   {"SPDXID": "SPDXRef-Package-EdgeC", "name": "EdgeC",
                    "licenseDeclared": "Apache-2.0"},
                   {"SPDXID": "SPDXRef-Package-probe", "name": "probe",
                    "licenseDeclared": "MIT"},
               ],
           }))
    _write(os.path.join(root, "usr/share/doc/edgec/sbom.cyclonedx.json"),
           json.dumps({
               "bomFormat": "CycloneDX",
               "specVersion": "1.5",
               "metadata": {"component": {"name": "EdgeC"}},
               "components": [{"name": "probe", "version": "1"}],
           }))
    _write(os.path.join(root, "usr/lib/sysusers.d/edgec.conf"),
           "u edge-iems - \"IEMS\" /var/lib/edgec /usr/sbin/nologin\n"
           "u edge-dcu - \"DCU\" /var/lib/edgec /usr/sbin/nologin\n"
           "u edge-launcher - \"EdgeC launcher\" /var/edgeos /usr/sbin/nologin\n"
           "g edgec -\ng edge-launcher -\nm edge-launcher edgec\n")
    _write(os.path.join(root, "usr/lib/tmpfiles.d/edgec.conf"),
           "d /var/lib/edgec 0775 edge-iems edgec -\n"
           "d /var/edgeos/apps 0775 root edgec -\n"
           "d /var/edgeos/data 0755 root root -\n"
           "d /var/edgeos/data/apps 0775 root edgec -\n")
    return root


def _pack_selftest(root, repo_root, arch_label, deb_arch, out_dir, stem):
    os.makedirs(out_dir, exist_ok=True)
    package_name = f"EdgeOS-0.0.0-Linux-{arch_label}"
    tgz_path = os.path.join(out_dir, f"{stem}.tar.gz")
    with tarfile.open(tgz_path, "w:gz") as archive:
        archive.add(root, arcname=package_name)
    deb_path = os.path.join(out_dir, f"{stem}.deb")
    deb_root = os.path.join(out_dir, f"{stem}-debroot")
    if os.path.exists(deb_root):
        shutil.rmtree(deb_root)
    shutil.copytree(root, deb_root, symlinks=True)
    control_dir = os.path.join(deb_root, "DEBIAN")
    os.makedirs(control_dir, exist_ok=True)
    os.chmod(deb_root, 0o755)
    os.chmod(control_dir, 0o755)
    _write(os.path.join(control_dir, "control"),
           f"Package: edgeos-selftest\nVersion: 0.0.0\n"
           f"Section: devel\nPriority: optional\nArchitecture: {deb_arch}\n"
           f"Maintainer: EdgeOS Architect <dev@edgeos.io>\n"
           f"Description: EdgeC packaging gate selftest fixture\n"
           f"Depends: libc6, libssl3\n")
    for name, mode in (("postinst", 0o755), ("postrm", 0o755), ("conffiles", 0o644)):
        source = os.path.join(repo_root, "packaging", "debian", name)
        target = os.path.join(control_dir, name)
        if os.path.isfile(source):
            shutil.copyfile(source, target)
            os.chmod(target, mode)
        elif name == "conffiles":
            _write(target, "/etc/edgec/iems.json\n/etc/edgec/dcu.json\n"
                            "/etc/edgec/zlog.conf\n/etc/edgeos/launcher-peers.conf\n")
    proc = _run(["dpkg-deb", "--root-owner-group", "--build", deb_root, deb_path])
    if proc.returncode != 0:
        proc = _run(["dpkg-deb", "--build", deb_root, deb_path])
    if proc.returncode != 0:
        raise RuntimeError(f"dpkg-deb build failed: {proc.stderr.strip()}")
    return tgz_path, deb_path


def _run_check(tgz_path, deb_path, local_lib):
    cmd = [sys.executable, os.path.abspath(__file__)]
    if tgz_path:
        cmd.extend(["--tgz", tgz_path])
    if deb_path:
        cmd.extend(["--deb", deb_path])
    cmd.extend(["--local-lib-dir", local_lib])
    return _run(cmd)


def selftest():
    cc = shutil.which("cc") or shutil.which("gcc")
    readelf = shutil.which("readelf")
    dpkg_deb = shutil.which("dpkg-deb")
    tar_bin = shutil.which("tar")
    if not cc or not readelf or not dpkg_deb or not tar_bin:
        print(f"{PREFIX} SKIP selftest: cc/readelf/dpkg-deb/tar unavailable")
        return 0
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    host_arch = _normalize_arch(platform.machine())
    if host_arch not in ("x86_64", "aarch64"):
        print(f"{PREFIX} SKIP selftest: unsupported host arch {host_arch}")
        return 0
    deb_arch = _deb_arch(host_arch)

    with tempfile.TemporaryDirectory(prefix="edgec-pkg-selftest-") as tmp:
        local_lib = os.path.join(tmp, "local-lib")
        os.makedirs(local_lib)
        lib_src = os.path.join(tmp, "probe_lib.c")
        bin_src = os.path.join(tmp, "probe_bin.c")
        _write(lib_src, LIB_SOURCE)
        _write(bin_src, PROBE_SOURCE)
        lib_real = os.path.join(local_lib, "libedgecprobe.so.1.0.0")
        proc = _run([cc, "-shared", "-fPIC", "-Wl,-soname,libedgecprobe.so.1",
                     "-o", lib_real, lib_src])
        if proc.returncode != 0:
            print(f"{PREFIX} FAIL selftest: cannot build probe library: {proc.stderr.strip()}")
            return 1
        os.symlink("libedgecprobe.so.1.0.0", os.path.join(local_lib, "libedgecprobe.so.1"))
        os.symlink("libedgecprobe.so.1", os.path.join(local_lib, "libedgecprobe.so"))
        probe_bin = os.path.join(tmp, "probe_bin")
        probe_libexec = os.path.join(tmp, "probe_libexec")
        for output, rpath in ((probe_bin, "$ORIGIN/../lib"),
                              (probe_libexec, "$ORIGIN/../../lib")):
            proc = _run([cc, bin_src, "-L", local_lib, "-ledgecprobe",
                         f"-Wl,-rpath,{rpath}", "-o", output])
            if proc.returncode != 0:
                print(f"{PREFIX} FAIL selftest: cannot build probe binary: "
                      f"{proc.stderr.strip()}")
                return 1
        probes = {"bin": probe_bin, "libexec": probe_libexec}

        good_root = _build_selftest_tree(tmp, repo_root, host_arch, probes, local_lib)
        good_tgz, good_deb = _pack_selftest(
            good_root, repo_root, host_arch, deb_arch,
            os.path.join(tmp, "good"), f"EdgeOS-0.0.0-Linux-{host_arch}")
        proc = _run_check(good_tgz, good_deb, local_lib)
        if proc.returncode != 0:
            print(f"{PREFIX} FAIL selftest: good fixture rejected:\n"
                  f"{proc.stdout}{proc.stderr}")
            return 1

        def mutate_and_expect(name, expected, mutate):
            variant = os.path.join(tmp, name)
            shutil.copytree(good_root, variant, symlinks=True)
            mutate(variant)
            stem = f"EdgeOS-0.0.0-Linux-{host_arch}"
            tgz, deb = _pack_selftest(variant, repo_root, host_arch, deb_arch,
                                      os.path.join(tmp, name + "-pkg"), stem)
            for label, tgz_arg, deb_arg in (("TGZ", tgz, None), ("DEB", None, deb)):
                proc = _run_check(tgz_arg, deb_arg, local_lib)
                output = proc.stdout + proc.stderr
                if proc.returncode == 0:
                    print(f"{PREFIX} FAIL selftest: {name} accepted {label}")
                    return False
                if expected not in output:
                    print(f"{PREFIX} FAIL selftest: {name} {label} rejected without "
                          f"{expected!r}:\n{output}")
                    return False
            return True

        def remove_lib(root):
            os.remove(os.path.join(root, "usr/lib/libedgecprobe.so.1"))
            os.remove(os.path.join(root, "usr/lib/libedgecprobe.so.1.0.0"))

        def remove_unit(root):
            os.remove(os.path.join(root, "usr/lib/systemd/system/edge-dcu.service"))

        def remove_license(root):
            os.remove(os.path.join(root, "usr/share/doc/edgec/LICENSE"))

        def break_execstart(root):
            unit = os.path.join(root, "usr/lib/systemd/system/edge-dcu.service")
            text = _read_text(unit).replace(
                "ExecStart=/usr/bin/dcu", "ExecStart=/usr/bin/edge-dcu-missing")
            _write(unit, text)

        cases = (
            ("missing-lib", "missing runtime shared library", remove_lib),
            ("missing-unit", "missing systemd unit", remove_unit),
            ("missing-license", "missing or empty usr/share/doc/edgec/LICENSE",
             remove_license),
            ("missing-execstart", "ExecStart path does not exist", break_execstart),
        )
        for name, expected, mutate in cases:
            if not mutate_and_expect(name, expected, mutate):
                return 1
        print(f"{PREFIX} selftest PASS: good TGZ+DEB accepted; missing lib/unit/LICENSE/"
              "ExecStart-target variants rejected in both formats")
    return 0


if __name__ == "__main__":
    sys.exit(main())
