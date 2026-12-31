#!/usr/bin/env python3
"""Console security wiring guard (#188).

Server-side console enforcement cannot silently regress back to a front-end
fake: the browser component must talk to the edge-webd console endpoint and
must not generate client-side audit CRCs / simulate privileged execution, and
edge-webd must own RBAC, two-man credential verification and audit sealing.
"""

import argparse
import os
import sys


def _read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def check(root):
    violations = []
    rules = (
        (
            "web/core/src/components/console/InteractiveShell.vue",
            ("/api/v1/debug/cli/exec", "supervisorToken"),
            ("Math.random(", "simulateLocalCommandDispatch", "localAuditTrail", "recordAudit"),
        ),
        (
            "go/cmd/edge-webd/console.go",
            (
                "handleConsoleExec",
                "verifyConsoleSupervisor",
                "consoleAuditCRC",
                "RBAC_PERMISSION_DENIED",
                "TWO_MAN_REQUIRED",
            ),
            (),
        ),
        (
            "go/cmd/edge-webd/server.go",
            ("/api/v1/debug/cli/exec", "handleConsoleExec", "handleConsoleAudit"),
            (),
        ),
        (
            "components/edge_mgmt/src/auth/console_rbac.c",
            ("is_readonly_command", "has_prefix_word"),
            (),
        ),
    )
    for rel, needed, forbidden in rules:
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            violations.append(f"CONSOLE_WIRING_VIOLATION missing {rel}")
            continue
        text = _read(path)
        for token in needed:
            if token not in text:
                violations.append(f"CONSOLE_WIRING_VIOLATION {rel}: missing {token}")
        for token in forbidden:
            if token in text:
                violations.append(f"CONSOLE_WIRING_VIOLATION {rel}: forbidden {token}")
    return violations


def main():
    parser = argparse.ArgumentParser(description="Console server-side security wiring guard")
    parser.add_argument("--root", default=".", help="repository root")
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    violations = check(root)
    if violations:
        print(f"❌ [CONSOLE_WIRING] {len(violations)} violation(s):")
        for item in violations:
            print(f"  - {item}")
        return 1
    print("✅ [CONSOLE_WIRING] frontend calls server console; edge-webd owns RBAC/two-man/audit")
    return 0


if __name__ == "__main__":
    sys.exit(main())
