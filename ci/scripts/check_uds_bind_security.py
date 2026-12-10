#!/usr/bin/env python3
"""check_uds_bind_security.py - UDS servers must bind safely and check peers.

A raw uv_pipe_bind/bind(AF_UNIX) outside the shared helper can expose a
world-accessible socket or race umask after threads have started. Every UDS
server must also verify SO_PEERCRED before serving a client.
"""

import argparse
import os
import re
import sys

RAW_BIND = re.compile(r"\buv_pipe_bind\s*\(|\bbind\s*\([^\n]*AF_UNIX")
PEER = re.compile(r"edge_uds_peer_|SO_PEERCRED|->peer_allowed\s*\(")
HELPER = "infra/platform/src/edge_uds_security.c"
SERVERS = (
    "infra/uds_rpc/src/rest_uds_server.c",
    "components/edge_mcp/src/transport/mcp_uds.c",
    "targets/iems/app/iems_ui_channel.c",
    "targets/iems/app/iems_north_listener.c",
    "targets/dcu/app/dcu_north_adapter.c",
)


def _iter_files(root):
    for base, dirs, files in os.walk(root):
        dirs[:] = [d for d in dirs if d not in (".git", "third-party", ".local", "build")]
        for name in files:
            if not name.endswith((".c", ".h")):
                continue
            path = os.path.join(base, name)
            rel = os.path.relpath(path, root).replace(os.sep, "/")
            if rel.startswith("tests/") or rel.endswith("edge_uds_security.c"):
                continue
            yield rel, path


def scan_text(rel, text):
    if rel.endswith("edge_uds_security.c"):
        return []
    problems = []
    if RAW_BIND.search(text):
        problems.append(f"{rel}: raw UDS bind outside edge_uds_bind helper")
    return problems


def scan_server_text(rel, text):
    if PEER.search(text):
        return []
    return [f"{rel}: no SO_PEERCRED / edge_uds_peer_ check"]


def scan(root):
    problems = []
    for rel, path in _iter_files(root):
        try:
            text = open(path, encoding="utf-8", errors="ignore").read()
        except OSError as exc:
            problems.append(f"{rel}: cannot read: {exc}")
            continue
        problems.extend(scan_text(rel, text))
    for rel in SERVERS:
        path = os.path.join(root, rel)
        if not os.path.exists(path):
            continue
        text = open(path, encoding="utf-8", errors="ignore").read()
        problems.extend(scan_server_text(rel, text))
    return problems


def selftest():
    bind_cases = [
        ("infra/platform/src/edge_uds_security.c", "uv_pipe_bind(p, path);", []),
        ("server.c", "int rc = edge_uds_bind(pipe, path);\nedge_uds_peer_allowed(c, uid, 0);", []),
        ("server.c", "uv_pipe_bind(pipe, path);", ["raw UDS bind"]),
        ("server.c", "bind(fd, (struct sockaddr *)&a, sizeof(a) /* AF_UNIX */);", ["raw UDS bind"]),
    ]
    for rel, text, expect in bind_cases:
        got = scan_text(rel, text)
        if bool(got) != bool(expect):
            print(f"❌ [UDS_BIND] selftest mismatch for {rel}: {got}")
            return 1
    peer_cases = [
        ("components/edge_mcp/src/transport/mcp_uds.c",
         "int rc = priv->ops->bind_pipe(pipe, path, 0660);\nif (!priv->ops->peer_allowed(c, uid, 0)) return;",
         []),
        ("components/edge_mcp/src/transport/mcp_uds.c",
         "int rc = priv->ops->bind_pipe(pipe, path, 0660);",
         ["no SO_PEERCRED"]),
        ("server.c", "edge_uds_peer_uid(c, &uid);", []),
    ]
    for rel, text, expect in peer_cases:
        got = scan_server_text(rel, text)
        if bool(got) != bool(expect):
            print(f"❌ [UDS_BIND] selftest mismatch for {rel}: {got}")
            return 1
    print("✅ [UDS_BIND] selftest passed.")
    return 0


def main():
    parser = argparse.ArgumentParser(description="Check safe UDS bind and peer checks.")
    parser.add_argument("--root", default=".")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    problems = scan(os.path.abspath(args.root))
    if problems:
        print("❌ [UDS_BIND] violations:")
        for problem in problems:
            print(f"   - {problem}")
        return 1
    print("✅ [UDS_BIND] clean.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
