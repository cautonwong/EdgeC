"""应用平台 P0 验收(IEMS + DCU 共用)。

只通过管理面断言:appctl(HTTP over UDS)、产品数据库、/proc 下的 app-host PID。
每个用例带 @case(tag=app_platform),`acceptance/run.sh app_platform` 用
`select: tag:app_platform` 选中。
"""
from __future__ import annotations

import json
import os
import signal
import socket
import sqlite3
import subprocess
import time
from pathlib import Path

import pytest

from testplatform.cases import case

RUN_DIR = Path(os.environ.get("IEMS_RUN_DIR") or os.environ.get("DCU_RUN_DIR")
               or "/tmp/edgec-app-platform-run")
CONFIG_PATH = RUN_DIR / "app_platform.json"


def _config() -> dict:
    assert CONFIG_PATH.exists(), f"product shell did not write {CONFIG_PATH}"
    return json.loads(CONFIG_PATH.read_text(encoding="utf-8"))


def _wait(predicate, timeout=15.0, what="condition"):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except (OSError, ValueError, KeyError, sqlite3.Error) as exc:
            last = exc
        time.sleep(0.05)
    raise AssertionError(f"timeout waiting for {what}: {last}")


def appctl(*args, expect_ok=True):
    cfg = _config()
    proc = subprocess.run([cfg["appctl"], *args, "--sock", cfg["sock"]],
                          capture_output=True, text=True, timeout=20)
    body = proc.stdout.strip()
    try:
        payload = json.loads(body)
    except json.JSONDecodeError:
        payload = None
    if expect_ok and proc.returncode != 0:
        raise AssertionError(f"appctl {' '.join(args)} failed: {body or proc.stderr}")
    if isinstance(payload, dict) and "data" in payload and "request_id" in payload:
        return payload["data"]
    return payload


def http_uds(method: str, path: str, payload: dict | None = None) -> tuple[int, dict]:
    cfg = _config()
    body = json.dumps(payload).encode() if payload is not None else b""
    request = (f"{method} {path} HTTP/1.1\r\nHost: localhost\r\n"
               f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\n"
               "Connection: close\r\n\r\n").encode() + body
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.settimeout(10)
    sock.connect(cfg["sock"])
    sock.sendall(request)
    chunks = []
    while True:
        chunk = sock.recv(65536)
        if not chunk:
            break
        chunks.append(chunk)
    sock.close()
    raw = b"".join(chunks)
    head, _, data = raw.partition(b"\r\n\r\n")
    status = int(head.split(b" ", 2)[1])
    try:
        parsed = json.loads(data.decode() or "{}")
    except json.JSONDecodeError:
        parsed = {"raw": data.decode(errors="replace")}
    return status, parsed


def db():
    return sqlite3.connect(_config()["db"], timeout=5)


def generation() -> int:
    con = db()
    try:
        row = con.execute("SELECT val FROM app_meta WHERE key='grant_generation'").fetchone()
        return int(row[0]) if row else 0
    finally:
        con.close()


def app_rows() -> list[dict]:
    return appctl("list") or []


def app_row(app_id: str):
    for row in app_rows():
        if row.get("id") == app_id:
            return row
    return None


def product_pid() -> int:
    cfg = _config()
    return int(Path(cfg["product_pid_file"]).read_text(encoding="utf-8").strip())


def app_host_pids() -> dict[str, int]:
    cfg = _config()
    parent = product_pid()
    try:
        children = Path(f"/proc/{parent}/task/{parent}/children").read_text().split()
    except OSError:
        return {}
    found = {}
    for child in children:
        try:
            cmdline = Path(f"/proc/{child}/cmdline").read_bytes().replace(b"\0", b" ")
        except OSError:
            continue
        if b"app-host" not in cmdline:
            continue
        for app_id in ("app-alpha", "app-beta"):
            if str(cfg["apps_root"]).encode() in cmdline and app_id.encode() in cmdline:
                found[app_id] = int(child)
    return found


@pytest.fixture(scope="module", autouse=True)
def _ready():
    cfg = _config()
    _wait(lambda: Path(cfg["sock"]).exists() and appctl("status", expect_ok=False), 20,
          "management socket")
    appctl("time", "--trust", expect_ok=False)
    yield


@case(id="APP_PLATFORM_000", clause="free: app platform bench liveness", tags=["app_platform"])
def test_bench_grid_device_answers(grid_simulator):
    """这台 support 设备让本轮有设备级装配与读数归属;应用平台断言在后续用例。"""
    assert grid_simulator.device.id == "app_platform_grid_01"


@case(id="APP_PLATFORM_001", clause="free: app platform P0 profile/signature/ABI", tags=["app_platform"])
def test_profile_signature_and_abi_rejected():
    cfg = _config()
    wrong = appctl("install", cfg["packages"]["wrong"], "--key", cfg["pubkey"], expect_ok=False)
    assert wrong is None or wrong.get("status") != "ok", "product-profile mismatch accepted"
    bad = Path(cfg["packages"]["wrong"]).read_bytes()
    tampered = Path(cfg["run_dir"]) / "tampered.eapp"
    tampered.write_bytes(bad[:20] + bytes([bad[20] ^ 0xFF]) + bad[21:])
    result = appctl("install", str(tampered), "--key", cfg["pubkey"], expect_ok=False)
    assert result is None or result.get("status") != "ok", "tampered signature accepted"
    abi2 = appctl("install", cfg["packages"]["abi2"], "--key", cfg["pubkey"], expect_ok=False)
    assert abi2 is None or abi2.get("status") != "ok", "abi 2 accepted"


@case(id="APP_PLATFORM_002", clause="free: app platform P0 Ed25519 install and run", tags=["app_platform"])
def test_signed_install_runs():
    cfg = _config()
    appctl("install", cfg["packages"]["alpha"], "--key", cfg["pubkey"])
    row = _wait(lambda: (lambda r: r if r and r.get("state") in (2, 3) else None)(
        app_row("app-alpha")), 15, "installed alpha")
    assert row["state"] == 2, row
    host_pid = _wait(lambda: app_host_pids().get("app-alpha"), 15, "alpha app-host")
    assert Path(f"/proc/{host_pid}").exists()


@case(id="APP_PLATFORM_003", clause="free: D-60 grant generation and revocation", tags=["app_platform"])
def test_grant_revoke_bumps_generation():
    before = generation()
    appctl("grant", "app-alpha", "tags.read", "--scope", '["U_A"]')
    granted = appctl("grants", "--app", "app-alpha") or []
    assert any(g.get("capability") == "tags.read" for g in granted), granted
    mid = generation()
    assert mid > before, f"grant did not bump generation: {before} -> {mid}"
    appctl("revoke", "app-alpha", "tags.read")
    left = appctl("grants", "--app", "app-alpha") or []
    assert not any(g.get("capability") == "tags.read" for g in left), left
    after = generation()
    assert after > mid, f"revoke did not bump generation: {mid} -> {after}"


@case(id="APP_PLATFORM_004", clause="free: app_secret AES-GCM and storage quota", tags=["app_platform"])
def test_secret_ciphertext_and_storage_quota():
    cfg = _config()
    appctl("install", cfg["packages"]["beta"], "--key", cfg["pubkey"])
    _wait(lambda: app_row("app-beta"), 15, "beta installed")
    con = db()
    try:
        quota = con.execute("SELECT storage_kb FROM app_limits WHERE app_id='app-beta'").fetchone()
        assert quota and int(quota[0]) == 16, quota
    finally:
        con.close()
    secret = bytes(range(24))
    status, payload = http_uds("PUT", "/api/v1/apps/app-beta/secrets/api_key",
                               {"value": secret.hex()})
    assert status == 200, payload
    con = db()
    try:
        row = con.execute(
            "SELECT ciphertext, nonce FROM app_secret WHERE app_id='app-beta' AND name='api_key'"
        ).fetchone()
        assert row is not None, "secret row missing"
        ciphertext, nonce = row
        assert len(nonce) == 12, f"GCM nonce length {len(nonce)}"
        assert ciphertext and secret not in ciphertext
    finally:
        con.close()


@case(id="APP_PLATFORM_005", clause="free: DEC-13 per-app crash isolation", tags=["app_platform"])
def test_crash_kills_only_the_faulting_app():
    cfg = _config()
    if not app_row("app-beta"):
        appctl("install", cfg["packages"]["beta"], "--key", cfg["pubkey"])
        _wait(lambda: app_row("app-beta"), 15, "beta installed")
    pids = _wait(lambda: app_host_pids() if len(app_host_pids()) >= 2 else None, 20,
                 "two app-host pids")
    alpha_pid, beta_pid = pids["app-alpha"], pids["app-beta"]
    os.kill(alpha_pid, signal.SIGKILL)
    new_alpha = _wait(lambda: (app_host_pids().get("app-alpha") if app_host_pids().get(
        "app-alpha") not in (None, alpha_pid) else None), 20, "alpha restarted")
    pids_after = app_host_pids()
    assert pids_after.get("app-beta") == beta_pid, "sibling app-host PID changed"
    assert Path(f"/proc/{beta_pid}").exists(), "sibling app-host died"
    assert app_row("app-beta")["state"] == 2, app_row("app-beta")
    assert app_row("app-alpha")["state"] == 2, app_row("app-alpha")
    assert new_alpha != alpha_pid
