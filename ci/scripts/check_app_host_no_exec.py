#!/usr/bin/env python3
"""Keep app-host unable to spawn processes or escape its sandbox.

The launcher's seccomp filter still allows execve/execveat for its own
fexecve, so a compromised app-host could exec a binary if the source ever
gained such a call. app-host, its SDK, and the host module never need one.
The app-host environment must also have no switch that skips the no-exec
filter, the launcher env bypass must go through the weak gate (production
returns false), and the launcher's read-only root remount must be recursive so
submounts cannot stay writable.
"""

import argparse
import os
import re
import sys

from c_source_scan import SHARED_PRUNE_DIRS

TARGETS = ("components/edge_app_host", "targets/app-host", "sdk/c")
DEGRADED_TARGETS = ("components/edge_app_host", "targets/app-host", "targets/edgeos-launcher", "sdk/c")
FORBIDDEN = re.compile(
    r"\b(?:execv|execve|execvp|execl|execle|execlp|execveat|posix_spawn|system|popen)\s*\("
)
DEGRADED_ESCAPE = re.compile(r"EDGEC_APP_HOST_ALLOW_DEGRADED")
LAUNCHER_BYPASS_ENV = re.compile(
    r'"EDGEC_LAUNCHER"|"EDGEC_LAUNCHER_REQUIRE_ISOLATION"')
LAUNCHER_BYPASS_GATE = re.compile(r"\bedge_launcher_env_bypass_allowed\s*\(")
COMMENTS = re.compile(r"/\*.*?\*/|//[^\n]*", re.DOTALL)
LAUNCHER_DIR = os.path.join("targets", "edgeos-launcher")
ROOT_MOUNT = re.compile(r'mount\s*\(\s*NULL\s*,\s*"/"\s*,[^)]*\)')
DATA_REMOUNT = re.compile(r"mount\s*\(\s*NULL\s*,\s*spec->data_dir\b[^;]*?\)", re.DOTALL)
DATA_MOUNT_FLAGS = ("MS_NOEXEC", "MS_NOSUID", "MS_NODEV")


def _source_files(root, target):
    base = os.path.join(root, target)
    if not os.path.isdir(base):
        return
    for dirpath, dirnames, filenames in os.walk(base):
        dirnames[:] = [d for d in dirnames if d not in SHARED_PRUNE_DIRS]
        for name in filenames:
            if name.endswith((".c", ".h")):
                yield os.path.join(dirpath, name)


def scan(root):
    violations = []
    for target in TARGETS:
        for path in _source_files(root, target):
            with open(path, "r", encoding="utf-8", errors="replace") as handle:
                stripped = COMMENTS.sub("", handle.read())
            for match in FORBIDDEN.finditer(stripped):
                line = stripped.count("\n", 0, match.start()) + 1
                violations.append(f"{path}:{line}: {match.group(0).strip()}")

    for target in DEGRADED_TARGETS:
        for path in _source_files(root, target):
            with open(path, "r", encoding="utf-8", errors="replace") as handle:
                text = handle.read()
            if DEGRADED_ESCAPE.search(text):
                violations.append(f"{path}: no-exec filter escape hatch is forbidden")

    for path in _source_files(root, os.path.join("targets")):
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            stripped = COMMENTS.sub("", handle.read())
        if LAUNCHER_BYPASS_ENV.search(stripped) and not LAUNCHER_BYPASS_GATE.search(stripped):
            violations.append(
                f"{path}: launcher env bypass must be gated by "
                "edge_launcher_env_bypass_allowed()")

    launcher_dir = os.path.join(root, LAUNCHER_DIR)
    if os.path.isdir(launcher_dir):
        for name in sorted(os.listdir(launcher_dir)):
            if not name.endswith(".c"):
                continue
            launcher = os.path.join(launcher_dir, name)
            with open(launcher, "r", encoding="utf-8", errors="replace") as handle:
                stripped = COMMENTS.sub("", handle.read())
            for match in ROOT_MOUNT.finditer(stripped):
                call = match.group(0)
                if "MS_RDONLY" in call and "MS_REC" not in call:
                    violations.append(
                        f"{launcher}: read-only root remount must include MS_REC")
            for match in DATA_REMOUNT.finditer(stripped):
                call = match.group(0)
                missing = [flag for flag in DATA_MOUNT_FLAGS if flag not in call]
                if missing:
                    violations.append(
                        f"{launcher}: data dir remount must include {', '.join(missing)}")
    return violations


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", default=".")
    args = parser.parse_args()
    violations = scan(os.path.abspath(args.root))
    if violations:
        print("[APP_HOST_NO_EXEC] process spawn calls or sandbox escapes in app platform:")
        for item in violations:
            print("  " + item)
        return 1
    print("[APP_HOST_NO_EXEC] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
