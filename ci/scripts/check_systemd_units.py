#!/usr/bin/env python3
"""check_systemd_units.py - W1-04 structural gate for deploy/systemd/*.service.

Parses the checked-in units and asserts the production sandbox/lifecycle
contract. This cannot prove the host applies them; it only refuses a unit file
that drops a required directive.

Usage:
    check_systemd_units.py --root <repo-root>
    check_systemd_units.py --selftest
"""

import argparse
import os
import shutil
import sys
import tempfile

PREFIX = "[SYSTEMD_UNITS]"
PRODUCT_UNITS = ("edge-dcu.service", "edge-iems.service", "edge-webd@.service")
ALL_UNITS = PRODUCT_UNITS + ("edgeos-launcher.service", "edgeos-launcher-helper.service")

REQUIRED_ALL = {
    "NoNewPrivileges": "yes",
    "ProtectSystem": "strict",
    "ProtectHome": "yes",
    "PrivateTmp": "yes",
    "Type": "notify",
    "WatchdogSec": "15s",
    "TimeoutStopSec": "15s",
    "Restart": "on-failure",
    "RestartSec": "2s",
    "LimitNOFILE": "4096",
}
REQUIRED_PRODUCT = {
    "ReadWritePaths": "/var/lib/edgec",
}


def parse_unit(path):
    values = {}
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            if not line or line.startswith(("#", ";", "[")):
                continue
            if "=" not in line:
                continue
            key, value = line.split("=", 1)
            values[key.strip()] = value.strip()
    return values


def check_unit(path):
    name = os.path.basename(path)
    values = parse_unit(path)
    failures = []
    for key, expected in REQUIRED_ALL.items():
        if values.get(key) != expected:
            failures.append(f"{key}={values.get(key, '<missing>')} (expected {expected})")
    if "--allow-sidecar-experimental" in values.get("ExecStart", ""):
        failures.append("ExecStart enables the experimental sidecar profile")
    for key, expected in REQUIRED_PRODUCT.items():
        if name in PRODUCT_UNITS:
            paths = values.get(key, "").split()
            if expected not in paths:
                failures.append(f"{key}={values.get(key, '<missing>')} (expected {expected})")
    if name in PRODUCT_UNITS:
        user = values.get("User", "")
        if not user or user == "root":
            failures.append(f"User={user or '<missing>'} (products must run non-root)")
    for key in ("MemoryMax", "CPUQuota"):
        if name in PRODUCT_UNITS and not values.get(key):
            failures.append(f"{key} is missing")
    if name == "edgeos-launcher.service":
        exec_start = values.get("ExecStart", "")
        tokens = exec_start.split()
        if values.get("User") != "edge-launcher":
            failures.append(f"User={values.get('User', '<missing>')} (launcher must run as edge-launcher)")
        if values.get("Group") != "edge-launcher":
            failures.append("Group=edge-launcher is missing")
        if "edgec" not in values.get("SupplementaryGroups", "").split():
            failures.append("SupplementaryGroups is missing edgec")
        if "CapabilityBoundingSet" not in values or values.get("CapabilityBoundingSet") != "":
            failures.append("CapabilityBoundingSet must be empty for the unprivileged launcher")
        if "edgeos-launcher-helper.service" not in values.get("After", ""):
            failures.append("After is missing edgeos-launcher-helper.service")
        for needle in ("/run/edgeos/launcher.sock", "--peers-file", "--pubkey"):
            if needle not in exec_start:
                failures.append(f"ExecStart is missing {needle}")
        helper_socket = None
        for index, token in enumerate(tokens):
            if token == "--helper-socket" and index + 1 < len(tokens):
                helper_socket = tokens[index + 1]
            elif token.startswith("--helper-socket="):
                helper_socket = token.split("=", 1)[1]
        if helper_socket != "/run/edgeos-helper/helper.sock":
            failures.append("ExecStart must pass --helper-socket /run/edgeos-helper/helper.sock")
        if "--forbid-root" not in tokens:
            failures.append("ExecStart is missing --forbid-root")
        if "/var/edgeos/apps" in values.get("ReadWritePaths", "").split():
            failures.append("ReadWritePaths must not include /var/edgeos/apps (launcher is non-root)")
        if "/var/edgeos/apps" not in values.get("ReadOnlyPaths", "").split():
            failures.append("ReadOnlyPaths is missing /var/edgeos/apps")
        if values.get("Delegate") != "yes":
            failures.append("Delegate=yes is missing for the delegated cgroup subtree")
        if any(token == "--allow-egress-loopback" or token.startswith("--allow-egress-loopback=")
               for token in tokens):
            failures.append("ExecStart enables loopback egress")
        cgroup_root = None
        for index, token in enumerate(tokens):
            if token == "--cgroup-root" and index + 1 < len(tokens):
                cgroup_root = tokens[index + 1]
            elif token.startswith("--cgroup-root="):
                cgroup_root = token.split("=", 1)[1]
        if not cgroup_root:
            failures.append("ExecStart is missing --cgroup-root inside the delegated subtree")
        elif not (cgroup_root.startswith("/sys/fs/cgroup/") and
                  cgroup_root != "/sys/fs/cgroup" and
                  "%N" not in cgroup_root and
                  ("%n" in cgroup_root or "edgeos-launcher.service" in cgroup_root)):
            failures.append(
                "--cgroup-root must point inside the unit's delegated cgroup subtree "
                "using %n or edgeos-launcher.service (not %N)"
            )
        for key in ("MemoryMax", "CPUQuota"):
            if values.get(key):
                failures.append(f"{key} must not cap delegated child apps")
    if name == "edgeos-launcher-helper.service":
        exec_start = values.get("ExecStart", "")
        tokens = exec_start.split()
        if values.get("User") != "root":
            failures.append("helper must run as User=root")
        if values.get("Group") != "edge-launcher":
            failures.append("Group=edge-launcher is missing")
        if values.get("RuntimeDirectory") != "edgeos-helper":
            failures.append("RuntimeDirectory=edgeos-helper is missing")
        if values.get("RuntimeDirectoryMode") != "0750":
            failures.append("RuntimeDirectoryMode=0750 is missing")
        if not tokens or tokens[0] != "/usr/libexec/edgeos/edgeos-launcher-helper":
            failures.append("ExecStart must invoke /usr/libexec/edgeos/edgeos-launcher-helper")
        for needle in ("--require-root", "--socket /run/edgeos-helper/helper.sock",
                       "--apps-root /var/edgeos/apps",
                       "--data-root /var/edgeos/data/apps",
                       "--cgroup-root /sys/fs/cgroup/system.slice/edgeos-launcher.service"):
            if needle not in exec_start:
                failures.append(f"helper ExecStart is missing {needle}")
        if any(token == "--allow-egress-loopback" or token.startswith("--allow-egress-loopback=")
               for token in tokens):
            failures.append("helper ExecStart enables loopback egress")
        if "--allow-sidecar-experimental" in exec_start:
            failures.append("helper ExecStart enables the experimental sidecar profile")
        caps = set(values.get("CapabilityBoundingSet", "").split())
        expected_caps = {"CAP_SETUID", "CAP_SETGID", "CAP_SYS_ADMIN", "CAP_CHOWN",
                         "CAP_DAC_OVERRIDE", "CAP_KILL"}
        if caps != expected_caps:
            failures.append(
                "helper CapabilityBoundingSet must be exactly "
                + " ".join(sorted(expected_caps))
            )
        write_paths = values.get("ReadWritePaths", "").split()
        for needed in ("/var/edgeos/apps", "/var/edgeos/data/apps"):
            if needed not in write_paths:
                failures.append(f"helper ReadWritePaths is missing {needed}")
    if name == "edge-iems.service" and "edge-launcher" not in values.get(
        "SupplementaryGroups", ""
    ):
        failures.append("SupplementaryGroups is missing edge-launcher")
    if name == "edge-iems.service":
        if "edgeos-launcher.service" not in values.get("After", ""):
            failures.append("After is missing edgeos-launcher.service")
        if "/var/edgeos/apps" not in values.get("ReadWritePaths", "").split():
            failures.append("ReadWritePaths is missing /var/edgeos/apps")
    return failures


def unit_dirs(root):
    dirs = [os.path.join(root, "deploy", "systemd")]
    targets = os.path.join(root, "targets")
    if os.path.isdir(targets):
        for name in sorted(os.listdir(targets)):
            candidate = os.path.join(targets, name, "systemd")
            if os.path.isdir(candidate):
                dirs.append(candidate)
    return dirs


def find_unit(root, name):
    for directory in unit_dirs(root):
        path = os.path.join(directory, name)
        if os.path.isfile(path):
            return path
    return None


def check_root(root):
    problems = []
    rc = 0
    for name in ALL_UNITS:
        path = find_unit(root, name)
        if path is None:
            problems.append(f"{name}: missing")
            continue
        failures = check_unit(path)
        if failures:
            rc = 1
            problems.append(f"{name}: " + "; ".join(failures))
    if problems:
        print(f"{PREFIX} FAIL")
        for problem in problems:
            print("  - " + problem)
    else:
        print(f"{PREFIX} PASS: {len(ALL_UNITS)} units satisfy the sandbox contract")
    return rc


def read_tree(unit_dir):
    tree = {}
    for name in os.listdir(unit_dir):
        if name.endswith(".service"):
            with open(os.path.join(unit_dir, name), encoding="utf-8") as handle:
                tree[name] = handle.read()
    return tree


def selftest():
    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    source = os.path.join(repo, "deploy", "systemd")
    if not os.path.isdir(source):
        print(f"{PREFIX} SKIP selftest: deploy/systemd unavailable")
        return 0
    with tempfile.TemporaryDirectory(prefix="edgec-units-") as tmp:
        good_root = os.path.join(tmp, "good")
        os.makedirs(os.path.join(good_root, "deploy"))
        shutil.copytree(source, os.path.join(good_root, "deploy", "systemd"))
        targets = os.path.join(repo, "targets")
        if os.path.isdir(targets):
            for name in sorted(os.listdir(targets)):
                unit_dir = os.path.join(targets, name, "systemd")
                if os.path.isdir(unit_dir):
                    dst = os.path.join(good_root, "targets", name, "systemd")
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    shutil.copytree(unit_dir, dst)
        if check_root(good_root) != 0:
            print(f"{PREFIX} FAIL selftest: good unit tree rejected")
            return 1

        bad_root = os.path.join(tmp, "bad")
        os.makedirs(os.path.join(bad_root, "deploy"))
        shutil.copytree(source, os.path.join(bad_root, "deploy", "systemd"))
        shutil.copytree(os.path.join(good_root, "targets"), os.path.join(bad_root, "targets"))
        bad_unit = os.path.join(bad_root, "targets", "dcu", "systemd", "edge-dcu.service")
        with open(bad_unit, encoding="utf-8") as handle:
            text = handle.read()
        text = text.replace("NoNewPrivileges=yes", "NoNewPrivileges=no")
        text = text.replace("User=edge-dcu", "User=root")
        with open(bad_unit, "w", encoding="utf-8") as handle:
            handle.write(text)
        if check_root(bad_root) == 0:
            print(f"{PREFIX} FAIL selftest: weakened unit tree accepted")
            return 1

        sidecar_root = os.path.join(tmp, "sidecar")
        os.makedirs(os.path.join(sidecar_root, "deploy"))
        shutil.copytree(source, os.path.join(sidecar_root, "deploy", "systemd"))
        shutil.copytree(os.path.join(good_root, "targets"),
                        os.path.join(sidecar_root, "targets"))
        sidecar_unit = os.path.join(sidecar_root, "targets", "dcu", "systemd",
                                    "edge-dcu.service")
        with open(sidecar_unit, encoding="utf-8") as handle:
            text = handle.read()
        text = text.replace("ExecStart=", "ExecStart=--allow-sidecar-experimental ", 1)
        with open(sidecar_unit, "w", encoding="utf-8") as handle:
            handle.write(text)
        if check_root(sidecar_root) == 0:
            print(f"{PREFIX} FAIL selftest: sidecar experimental unit accepted")
            return 1

        launcher_mutations = (
            ("Delegate=yes", "Delegate=no", "launcher without Delegate=yes"),
            ("--cgroup-root /sys/fs/cgroup/system.slice/%n",
             "--cgroup-root /sys/fs/cgroup", "launcher cgroup root outside delegated subtree"),
            ("--cgroup-root /sys/fs/cgroup/system.slice/%n",
             "--cgroup-root /sys/fs/cgroup/system.slice/%N",
             "launcher cgroup root %N outside unit subtree"),
            ("ExecStart=", "ExecStart=--allow-egress-loopback ", "launcher loopback egress"),
            ("Delegate=yes", "Delegate=yes\nMemoryMax=128M", "launcher unit memory cap"),
            ("Delegate=yes", "Delegate=yes\nCPUQuota=50%", "launcher unit CPU quota"),
            ("User=edge-launcher", "User=root", "launcher running as root"),
            (" --helper-socket /run/edgeos-helper/helper.sock", "",
             "launcher without --helper-socket"),
            (" --forbid-root", "", "launcher without --forbid-root"),
            ("CapabilityBoundingSet=\n", "CapabilityBoundingSet=CAP_SYS_ADMIN\n",
             "launcher with capabilities"),
            ("ReadOnlyPaths=/var/edgeos/apps", "ReadWritePaths=/var/edgeos/apps",
             "launcher writable apps path"),
            ("After=network.target edgeos-launcher-helper.service", "After=network.target",
             "launcher without helper ordering"),
        )
        helper_mutations = (
            ("User=root", "User=edge-launcher", "helper running non-root"),
            (" --require-root", "", "helper without --require-root"),
            ("ExecStart=", "ExecStart=--allow-egress-loopback ", "helper loopback egress"),
            ("ExecStart=", "ExecStart=--allow-sidecar-experimental ",
             "helper sidecar experimental"),
            ("CapabilityBoundingSet=CAP_SETUID",
             "CapabilityBoundingSet=CAP_SYS_PTRACE CAP_SETUID", "helper extra capability"),
            ("ReadWritePaths=/var/edgeos/apps /var/edgeos/data/apps",
             "ReadWritePaths=/var/edgeos/apps", "helper missing data write path"),
        )
        for unit_name, mutations in (
            ("edgeos-launcher.service", launcher_mutations),
            ("edgeos-launcher-helper.service", helper_mutations),
        ):
            for old, new, label in mutations:
                mutation_root = os.path.join(tmp, "mut-" + label.replace(" ", "-"))
                os.makedirs(os.path.join(mutation_root, "deploy"))
                shutil.copytree(source, os.path.join(mutation_root, "deploy", "systemd"))
                shutil.copytree(os.path.join(good_root, "targets"),
                                os.path.join(mutation_root, "targets"))
                unit_path = os.path.join(mutation_root, "deploy", "systemd", unit_name)
                with open(unit_path, encoding="utf-8") as handle:
                    text = handle.read()
                if old not in text:
                    print(f"{PREFIX} FAIL selftest: fixture missing {old!r} in {unit_name}")
                    return 1
                text = text.replace(old, new, 1)
                with open(unit_path, "w", encoding="utf-8") as handle:
                    handle.write(text)
                if check_root(mutation_root) == 0:
                    print(f"{PREFIX} FAIL selftest: {label} accepted")
                    return 1
        print(f"{PREFIX} selftest PASS: hardened units accepted; weakened unit rejected; "
              "experimental sidecar unit rejected; launcher/helper privilege, capability, "
              "cgroup, egress and write-path mutations rejected")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    return check_root(os.path.abspath(args.root))


if __name__ == "__main__":
    sys.exit(main())
