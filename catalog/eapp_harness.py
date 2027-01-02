#!/usr/bin/env python3
"""Fake-host harness that really builds and runs .eapp samples.

Shared by catalog/check_catalog.py (seed ``eapp-host-run`` verifies) and
ci/scripts/check_eapp_ci.py (six-language samples + northbound samples).

Every scenario spawns the sample as a child process with an inherited
socketpair fd (``--fd N``, defaulting to fd 3 in the samples, matching the
launcher convention), plays the host side of the SDK wire protocol
(4-byte big-endian length + UTF-8 JSON), answers the app's host calls,
and asserts the exact calls/values the app made.  A scenario passes only
when the child exits 0 *and* every assertion held; a missing toolchain is
a named failure, never a silent skip.

Northbound scenarios additionally run a loopback fake peer in-process:
an MQTT fake broker and a DL/T 698.45 terminal simulator.  They are
explicitly not real hardware and make no claim about a real broker,
meter, or master station.
"""

import hashlib
import importlib.util
import json
import math
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading

LOCAL_INCLUDE = ".local/linux-x86_64/include"
LOCAL_LIB = ".local/linux-x86_64/lib"


class HarnessError(Exception):
    pass


def _read_exact(sock, size):
    chunks = []
    while size:
        chunk = sock.recv(size)
        if not chunk:
            raise HarnessError("peer closed the connection")
        chunks.append(chunk)
        size -= len(chunk)
    return b"".join(chunks)


def read_frame(sock):
    size = struct.unpack(">I", _read_exact(sock, 4))[0]
    if size == 0 or size > (1 << 20):
        raise HarnessError(f"bad frame size {size}")
    return json.loads(_read_exact(sock, size).decode("utf-8"))


def write_frame(sock, message):
    payload = json.dumps(message, separators=(",", ":")).encode("utf-8")
    sock.sendall(struct.pack(">I", len(payload)) + payload)


class Host:
    """Host side of one app connection; records every app call."""

    def __init__(self, sock):
        self.sock = sock
        self.calls = []

    def send(self, message):
        write_frame(self.sock, message)

    def recv(self):
        return read_frame(self.sock)

    def hello(self):
        self.send({"id": 9001, "fn": "hello", "args": {}})
        ack = self.recv()
        if ack.get("id") != 9001 or ack.get("ok") is not True:
            raise HarnessError(f"hello ack mismatch: {ack!r}")
        abi = (ack.get("result") or {}).get("abi")
        if not abi:
            raise HarnessError(f"hello ack missing abi: {ack!r}")
        return abi

    def expect_call(self, fn, result=None, code=None):
        request = self.recv()
        got = request.get("fn")
        if got != fn:
            raise HarnessError(f"expected call {fn}, got {got}: {request!r}")
        self.calls.append(request)
        if code is not None:
            self.send({"id": request.get("id"), "ok": False, "code": code})
        else:
            self.send({"id": request.get("id"), "ok": True,
                       "result": result if result is not None else {}})
        return request.get("args") or {}

    def app_stop(self):
        self.send({"id": 9002, "fn": "app_stop", "args": {}})
        ack = self.recv()
        if ack.get("id") != 9002 or ack.get("ok") is not True:
            raise HarnessError(f"app_stop ack mismatch: {ack!r}")


def _cache_dir(name):
    """Shared build cache across scenarios/runs in one CI job.

    Cold Go/Rust builds dominate this gate; per-scenario temp caches
    would repay that cost for every sample.
    """
    path = os.path.join(tempfile.gettempdir(), "edgec-eapp-cache", name)
    os.makedirs(path, exist_ok=True)
    return path


def _tool(name):
    path = shutil.which(name)
    if not path:
        raise HarnessError(f"{name} not found (prerequisite missing)")
    return path


def _run_build(cmd, cwd=None, env=None):
    proc = subprocess.run(cmd, cwd=cwd, env=env, capture_output=True,
                          text=True, timeout=300)
    if proc.returncode != 0:
        raise HarnessError(
            f"build failed ({' '.join(cmd)}):\n{proc.stdout}{proc.stderr}")
    return proc


def run_app(root, argv, scenario, env_extra=None, timeout=20):
    """Spawn argv with a socketpair fd; scenario(host) drives/asserts."""
    host_sock, app_sock = socket.socketpair()
    host_sock.settimeout(timeout)
    env = dict(os.environ)
    env.setdefault("EDGEC_SOURCE_DIR", root)
    if env_extra:
        env.update(env_extra)
    full_argv = [a.replace("{fd}", str(app_sock.fileno())) for a in argv]
    proc = subprocess.Popen(
        full_argv, cwd=root, env=env, pass_fds=(app_sock.fileno(),),
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    app_sock.close()
    host = Host(host_sock)
    error = None
    try:
        scenario(host)
    except Exception as exc:  # assertion or transport failure
        error = exc
    finally:
        host_sock.close()
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate()
        raise HarnessError(
            f"app did not exit within {timeout}s: {full_argv}\n{out}{err}")
    if error is not None:
        raise HarnessError(f"{error}\napp stdout: {out}\napp stderr: {err}")
    if proc.returncode != 0:
        raise HarnessError(
            f"app exited rc={proc.returncode}: {full_argv}\n{out}{err}")
    return out


def _gcc_build(root, tmp, name, sources, includes, libs=(), defines=(),
               compiler="gcc", std=None):
    exe = os.path.join(tmp, name)
    cmd = [_tool(compiler), "-Wall", "-Wextra"]
    if std:
        cmd.append(std)
    cmd += [f"-I{os.path.join(root, i)}" for i in includes]
    cmd += [f"-D{d}" for d in defines]
    cmd += [os.path.join(root, s) for s in sources]
    cmd += [lib if lib.startswith("-") else os.path.join(root, lib)
            for lib in libs]
    cmd += ["-o", exe]
    _run_build(cmd)
    return exe


# --------------------------------------------------------------------------
# Language .eapp samples: hello -> resolve -> read -> publish(+1.0) -> log
# --------------------------------------------------------------------------

def _lang_scenario(lang):
    def scenario(host):
        host.hello()
        args = host.expect_call(
            "point_resolve", {"handle": 7, "access": "rw"})
        want_name = f"app.lang-{lang}.value"
        if args.get("name") != want_name:
            raise HarnessError(f"resolve name {args.get('name')!r} != {want_name!r}")
        args = host.expect_call("point_read", {
            "value": {"float": 220.5}, "quality": "good",
            "source_ts": 1720000000000})
        if args.get("handle") != 7:
            raise HarnessError(f"read handle {args.get('handle')!r} != 7")
        args = host.expect_call("point_publish", {})
        sample = args.get("sample") or {}
        value = (sample.get("value") or {}).get("float")
        if args.get("handle") != 7 or value != 221.5:
            raise HarnessError(f"publish mismatch: {args!r} (want float 221.5)")
        if sample.get("quality") != "good":
            raise HarnessError(f"publish quality mismatch: {sample!r}")
        args = host.expect_call("log", {})
        if f"lang-{lang}" not in str(args.get("message", "")):
            raise HarnessError(f"log message mismatch: {args!r}")
    return scenario


def _build_lang(root, lang, tmp):
    base = f"examples/extension_apps/lang/{lang}"
    if lang == "c":
        exe = _gcc_build(
            root, tmp, "lang-c",
            [f"{base}/main.c", "sdk/c/edge_app_sdk.c"],
            ["sdk/c", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a"])
        return [exe, "--fd", "{fd}"], {}
    if lang == "cpp":
        exe = _gcc_build(
            root, tmp, "lang-cpp", [f"{base}/main.cpp"],
            ["sdk/cpp", LOCAL_INCLUDE], compiler="g++", std="-std=c++17")
        return [exe, "--fd", "{fd}"], {}
    if lang == "go":
        exe = os.path.join(tmp, "lang-go")
        env = dict(os.environ, GOFLAGS="-mod=mod", GOPROXY="off",
                   GOCACHE=_cache_dir("gocache"))
        _run_build([_tool("go"), "build", "-o", exe, "."],
                   cwd=os.path.join(root, base), env=env)
        return [exe, "--fd", "{fd}"], {}
    if lang == "js":
        return [_tool("node"), os.path.join(root, base, "main.mjs"),
                "--fd", "{fd}"], {}
    if lang == "python":
        env = {"PYTHONPATH": os.path.join(root, "sdk/python")}
        return [sys.executable, os.path.join(root, base, "main.py"),
                "--fd", "{fd}"], env
    if lang == "rust":
        env = dict(os.environ, CARGO_TARGET_DIR=_cache_dir("cargo-lang"))
        _run_build([_tool("cargo"), "build", "--offline",
                    "--manifest-path", os.path.join(root, base, "Cargo.toml")],
                   env=env)
        exe = os.path.join(_cache_dir("cargo-lang"), "debug", "lang-rust")
        return [exe, "--fd", "{fd}"], {}
    raise HarnessError(f"unknown language {lang!r}")


def run_lang_sample(root, lang):
    with tempfile.TemporaryDirectory() as tmp:
        argv, env = _build_lang(root, lang, tmp)
        run_app(root, argv, _lang_scenario(lang), env_extra=env)
    return f"lang-{lang} .eapp built, ran, publish asserted"


# --------------------------------------------------------------------------
# Reference apps and sidecars (catalog seeds)
# --------------------------------------------------------------------------

def run_ref_driver(root):
    def scenario(host):
        host.hello()
        host.expect_call("health_report", {})
        args = host.expect_call("point_resolve", {"handle": 7, "access": "rw"})
        if args.get("name") != "app.ref-driver.value":
            raise HarnessError(f"resolve mismatch: {args!r}")
        args = host.expect_call("point_publish_batch", {"count": 10})
        items = args.get("items") or []
        if len(items) != 10 or items[0].get("handle") != 7:
            raise HarnessError(f"publish_batch mismatch: {args!r}")
        values = [((i.get("sample") or {}).get("value") or {}).get("float")
                  for i in items]
        if values != [float(i + 1) for i in range(10)]:
            raise HarnessError(f"publish_batch values mismatch: {values!r}")
        host.expect_call("log", {})
        host.send({"id": 9003, "fn": "app_on_event", "args": {
            "kind": "command_write",
            "payload": json.dumps({"req_id": "cmd-1"})}})
        args = host.expect_call("command_ack", {})
        ack = args.get("ack") or {}
        if ack.get("req_id") != "cmd-1" or ack.get("ok") is not True:
            raise HarnessError(f"command_ack mismatch: {args!r}")
        event_ack = host.recv()
        if event_ack.get("id") != 9003:
            raise HarnessError(f"event ack mismatch: {event_ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "ref-driver",
            ["examples/extension_apps/driver/driver_app.c",
             "examples/extension_apps/common/ref_app_common.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "examples/extension_apps/common", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return "ref-driver built, ran, batch+command_ack asserted"


def run_ref_connector(root):
    def scenario(host):
        host.hello()
        host.expect_call("health_report", {})
        args = host.expect_call("secret_get", {"value": "loopback-secret"})
        if args.get("key") != "cloud.token":
            raise HarnessError(f"secret_get mismatch: {args!r}")
        host.expect_call("secret_get", code="denied_scope")
        host.expect_call("stream_pull", {"records": [
            {"cursor": 1, "body": "record-1"}]})
        args = host.expect_call("command_submit", {"req_id": "connector-req-1"})
        if args.get("req_id") != "connector-req-1":
            raise HarnessError(f"command_submit mismatch: {args!r}")
        args = host.expect_call("log", {})
        if "runs=1" not in str(args.get("message", "")):
            raise HarnessError(f"connector log mismatch: {args!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "ref-connector",
            ["examples/extension_apps/connector/connector_app.c",
             "examples/extension_apps/common/ref_app_common.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "examples/extension_apps/common", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", f"{LOCAL_LIB}/libsqlite3.a"])
        home = os.path.join(tmp, "home")
        os.makedirs(home)
        run_app(root, [exe, "--fd", "{fd}"], scenario,
                env_extra={"HOME": home})
        if not os.path.exists(os.path.join(home, "connector.db")):
            raise HarnessError("connector.db was not created in data_dir")
    return "ref-connector built, ran, secret/stream/command asserted"


def _sidecar_scenario(lang):
    def scenario(host):
        host.hello()
        host.send({"id": 9003, "fn": "app_on_event",
                   "args": {"kind": "tick"}})
        args = host.expect_call("point_resolve", {"handle": 7, "access": "ro"})
        if args.get("name") != "voltage":
            raise HarnessError(f"resolve mismatch: {args!r}")
        host.expect_call("point_read", {
            "value": {"float": 220.5}, "quality": "good",
            "source_ts": 1720000000000})
        args = host.expect_call("log", {})
        if "220.5" not in str(args.get("message", "")):
            raise HarnessError(f"sidecar log mismatch: {args!r}")
        host.expect_call("now", {"now_ms": 1720000000000})
        host.expect_call("log", {})
        ack = host.recv()
        if ack.get("id") != 9003:
            raise HarnessError(f"tick ack mismatch: {ack!r}")
        host.send({"id": 9004, "fn": "app_on_event",
                   "args": {"kind": "app_will_stop"}})
        host.expect_call("log", {})
        ack = host.recv()
        if ack.get("id") != 9004:
            raise HarnessError(f"stop ack mismatch: {ack!r}")
    return scenario


def run_sidecar_python(root):
    argv = [sys.executable,
            os.path.join(root, "examples/sidecar/python/app.py"),
            "--fd", "{fd}"]
    run_app(root, argv, _sidecar_scenario("python"))
    return "sidecar-python ran, tick resolve/read/log asserted"


def run_sidecar_go(root):
    with tempfile.TemporaryDirectory() as tmp:
        exe = os.path.join(tmp, "sidecar-go")
        env = dict(os.environ, GOFLAGS="-mod=mod", GOPROXY="off",
                   GOCACHE=_cache_dir("gocache"))
        _run_build([_tool("go"), "build", "-o", exe, "."],
                   cwd=os.path.join(root, "examples/sidecar/go"), env=env)
        run_app(root, [exe, "--fd", "{fd}"], _sidecar_scenario("go"))
    return "sidecar-go built, ran, tick resolve/read/log asserted"


# --------------------------------------------------------------------------
# Northbound samples: MQTT fake broker + DL/T 698.45 terminal simulator
# --------------------------------------------------------------------------

def _mqtt_read_packet(conn):
    first = _read_exact(conn, 1)[0]
    multiplier = 1
    remaining = 0
    while True:
        digit = _read_exact(conn, 1)[0]
        remaining += (digit & 0x7F) * multiplier
        multiplier *= 128
        if not digit & 0x80:
            break
    body = _read_exact(conn, remaining) if remaining else b""
    return first, body


def _mqtt_string(body, offset):
    length = struct.unpack(">H", body[offset:offset + 2])[0]
    start = offset + 2
    return body[start:start + length].decode("utf-8"), start + length


class FakeBroker(threading.Thread):
    """Minimal MQTT 3.1.1 loopback broker: CONNECT/PUBLISH/PING/DISCONNECT."""

    def __init__(self):
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.observed = {}
        self.error = None

    def run(self):
        try:
            conn, _ = self.listener.accept()
            conn.settimeout(15)
            with conn:
                first, body = _mqtt_read_packet(conn)
                if first >> 4 != 1:
                    raise HarnessError(f"expected CONNECT, got type {first >> 4}")
                proto, off = _mqtt_string(body, 0)
                level = body[off]
                client_id, _ = _mqtt_string(body, off + 4)
                self.observed.update(proto=proto, level=level,
                                     client_id=client_id)
                conn.sendall(b"\x20\x02\x00\x00")  # CONNACK accepted
                first, body = _mqtt_read_packet(conn)
                if first >> 4 != 3:
                    raise HarnessError(f"expected PUBLISH, got type {first >> 4}")
                topic, off = _mqtt_string(body, 0)
                self.observed.update(
                    topic=topic,
                    payload=json.loads(body[off:].decode("utf-8")))
                first, _ = _mqtt_read_packet(conn)
                if first >> 4 != 12:
                    raise HarnessError(f"expected PINGREQ, got type {first >> 4}")
                conn.sendall(b"\xd0\x00")  # PINGRESP
                first, _ = _mqtt_read_packet(conn)
                if first >> 4 != 14:
                    raise HarnessError(
                        f"expected DISCONNECT, got type {first >> 4}")
        except Exception as exc:
            self.error = exc
        finally:
            self.listener.close()


class MultiFakeBroker(threading.Thread):
    """Loopback MQTT 3.1.1 broker accepting multiple sequential connections.

    Unlike FakeBroker (single connection, one PUBLISH), this broker serves
    the carbon-metering-pack retry scenario: it accepts connections until
    stopped, answers CONNECT with CONNACK, records every QoS0 PUBLISH
    (topic + parsed JSON payload), answers PINGREQ with PINGRESP and closes
    the connection on DISCONNECT before accepting the next one.
    """

    def __init__(self, port=0):
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", port))
        self.listener.listen(8)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.connections = []
        self.error = None
        self._stop_event = threading.Event()

    def run(self):
        try:
            while not self._stop_event.is_set():
                try:
                    conn, _ = self.listener.accept()
                except socket.timeout:
                    continue
                except OSError:
                    if self._stop_event.is_set():
                        break
                    raise
                conn.settimeout(5)
                with conn:
                    first, body = _mqtt_read_packet(conn)
                    if first >> 4 != 1:
                        raise HarnessError(
                            f"expected CONNECT, got type {first >> 4}")
                    proto, off = _mqtt_string(body, 0)
                    level = body[off]
                    client_id, _ = _mqtt_string(body, off + 4)
                    entry = {"proto": proto, "level": level,
                             "client_id": client_id, "publishes": []}
                    self.connections.append(entry)
                    conn.sendall(b"\x20\x02\x00\x00")  # CONNACK accepted
                    while True:
                        first, body = _mqtt_read_packet(conn)
                        packet_type = first >> 4
                        if packet_type == 3:  # PUBLISH (must be QoS0)
                            if ((first >> 1) & 0x3) != 0:
                                raise HarnessError(
                                    "expected QoS0 PUBLISH, got QoS "
                                    f"{(first >> 1) & 0x3}")
                            topic, off = _mqtt_string(body, 0)
                            payload = json.loads(body[off:].decode("utf-8"))
                            entry["publishes"].append(
                                {"topic": topic, "payload": payload})
                        elif packet_type == 12:  # PINGREQ
                            conn.sendall(b"\xd0\x00")
                        elif packet_type == 14:  # DISCONNECT
                            break
                        else:
                            raise HarnessError(
                                f"unexpected MQTT packet type {packet_type}")
        except Exception as exc:
            self.error = exc

    def stop(self):
        self._stop_event.set()
        try:
            self.listener.close()
        except OSError:
            pass
        self.join(timeout=5)


def run_northbound_mqtt(root):
    broker = FakeBroker()
    broker.start()

    def scenario(host):
        host.hello()
        host.expect_call("point_resolve", {"handle": 7, "access": "ro"})
        host.expect_call("point_read", {
            "value": {"float": 220.5}, "quality": "good",
            "source_ts": 1720000000000})
        args = host.expect_call("log", {})
        if "northbound-mqtt" not in str(args.get("message", "")):
            raise HarnessError(f"log mismatch: {args!r}")

    argv = [sys.executable, os.path.join(
        root, "examples/extension_apps/northbound-mqtt/mqtt_app.py"),
        "--fd", "{fd}"]
    env = {"PYTHONPATH": os.path.join(root, "sdk/python"),
           "EDGEC_MQTT_HOST": "127.0.0.1",
           "EDGEC_MQTT_PORT": str(broker.port)}
    run_app(root, argv, scenario, env_extra=env)
    broker.join(timeout=15)
    if broker.error is not None:
        raise HarnessError(f"fake broker: {broker.error}")
    obs = broker.observed
    if obs.get("proto") != "MQTT" or obs.get("level") != 4:
        raise HarnessError(f"CONNECT mismatch: {obs!r}")
    if obs.get("client_id") != "edgec-northbound-mqtt":
        raise HarnessError(f"client_id mismatch: {obs!r}")
    if obs.get("topic") != "edgec/northbound/telemetry":
        raise HarnessError(f"topic mismatch: {obs!r}")
    if (obs.get("payload") or {}).get("value") != 220.5:
        raise HarnessError(f"payload mismatch: {obs!r}")
    return "northbound-mqtt .eapp ran against loopback fake broker, " \
           "CONNECT/PUBLISH/PING asserted (not a real broker)"


def dlt698_fcs(data):
    """DL/T 698.45 FCS16 (reflected CRC-16, poly 0x8408, init/xor 0xFFFF)."""
    fcs = 0xFFFF
    for byte in data:
        fcs ^= byte
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    return fcs ^ 0xFFFF


def dlt698_frame(ctrl, addr, apdu):
    body = struct.pack("<H", 0) + bytes([ctrl, (len(addr) - 1) & 0x3F])
    body += addr + b"\x10"  # CA
    header_len = len(body) + 2
    total = 1 + header_len + len(apdu) + 2 + 1
    body = struct.pack("<H", (total - 2) & 0x3FFF) + body[2:]
    body += struct.pack("<H", dlt698_fcs(body)) + apdu
    return b"\x68" + body + struct.pack("<H", dlt698_fcs(body)) + b"\x16"


def dlt698_parse(frame):
    if len(frame) < 12 or frame[0] != 0x68 or frame[-1] != 0x16:
        raise HarnessError(f"698 frame head/tail mismatch: {frame.hex()}")
    length = struct.unpack("<H", frame[1:3])[0] & 0x3FFF
    if length != len(frame) - 2:
        raise HarnessError(f"698 length {length} != {len(frame) - 2}")
    addr_len = (frame[4] & 0x3F) + 1
    hcs_off = 5 + addr_len + 1
    hcs = struct.unpack("<H", frame[hcs_off:hcs_off + 2])[0]
    if hcs != dlt698_fcs(frame[1:hcs_off]):
        raise HarnessError("698 HCS mismatch")
    fcs = struct.unpack("<H", frame[-3:-1])[0]
    if fcs != dlt698_fcs(frame[1:-3]):
        raise HarnessError("698 FCS mismatch")
    return {
        "ctrl": frame[3],
        "addr": frame[5:5 + addr_len],
        "apdu": frame[hcs_off + 2:-3],
    }


class FakeTerminal698(threading.Thread):
    """DL/T 698.45 terminal simulator answering one GET-Request.Normal."""

    ADDR = bytes([0x01, 0x02, 0x03, 0x04, 0x05, 0x06])
    OAD = 0x20000200

    def __init__(self):
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.port = self.listener.getsockname()[1]
        self.observed = {}
        self.error = None

    def run(self):
        try:
            conn, _ = self.listener.accept()
            conn.settimeout(15)
            with conn:
                buf = b""
                while len(buf) < 3 or len(buf) < (
                        (struct.unpack("<H", buf[1:3])[0] & 0x3FFF) + 2):
                    chunk = conn.recv(4096)
                    if not chunk:
                        raise HarnessError("698 peer closed early")
                    buf += chunk
                parsed = dlt698_parse(buf)
                apdu = parsed["apdu"]
                self.observed = parsed
                if parsed["ctrl"] != 0x43:
                    raise HarnessError(f"698 ctrl {parsed['ctrl']:#x} != 0x43")
                if parsed["addr"] != self.ADDR:
                    raise HarnessError(f"698 addr mismatch: {parsed['addr'].hex()}")
                want = b"\x05\x01" + apdu[2:3] + struct.pack(">I", self.OAD) \
                    + b"\x00"
                if apdu != want:
                    raise HarnessError(
                        f"698 GET APDU mismatch: {apdu.hex()} != {want.hex()}")
                # GET-Response.Normal: 85 01 PIID OAD 01 Data 00 00
                # Data = A-XDR long-unsigned 2205 (220.5 V x10).
                resp_apdu = b"\x85\x01" + apdu[2:3] \
                    + struct.pack(">I", self.OAD) \
                    + b"\x01\x12\x08\x9d\x00\x00"
                conn.sendall(dlt698_frame(0xC3, self.ADDR, resp_apdu))
        except Exception as exc:
            self.error = exc
        finally:
            self.listener.close()


def run_northbound_698(root):
    terminal = FakeTerminal698()
    terminal.start()

    def scenario(host):
        host.hello()
        host.expect_call("point_resolve", {"handle": 7, "access": "rw"})
        args = host.expect_call("point_publish", {})
        value = ((args.get("sample") or {}).get("value") or {}).get("float")
        if args.get("handle") != 7 or value != 220.5:
            raise HarnessError(f"698 publish mismatch: {args!r}")
        args = host.expect_call("log", {})
        if "northbound-698" not in str(args.get("message", "")):
            raise HarnessError(f"log mismatch: {args!r}")

    argv = [sys.executable, os.path.join(
        root, "examples/extension_apps/northbound-698/dlt698_master_app.py"),
        "--fd", "{fd}"]
    env = {"PYTHONPATH": os.path.join(root, "sdk/python"),
           "EDGEC_698_HOST": "127.0.0.1",
           "EDGEC_698_PORT": str(terminal.port)}
    run_app(root, argv, scenario, env_extra=env)
    terminal.join(timeout=15)
    if terminal.error is not None:
        raise HarnessError(f"fake 698 terminal: {terminal.error}")
    return "northbound-698 .eapp ran against loopback terminal simulator, " \
           "GET frame HCS/FCS/APDU and publish asserted (not real hardware)"


# --------------------------------------------------------------------------
# iems-demand-control seed: 需量 / 防逆流 / 峰谷 four-tick assertion
# --------------------------------------------------------------------------

def run_iems_demand_control(root):
    handles = {"GRID_KW": 11, "DEMAND_KW": 12, "SOC_PCT": 13,
               "SECOND_OF_DAY": 14,
               "app.iems-demand-control.pcs_target_kw": 15}
    # (second_of_day, grid, demand, soc, soc_quality, want_target, reason)
    ticks = [
        (7200, 100.0, 100.0, 50.0, "good", -60.0, "tou_charge"),
        (43200, 500.0, 480.0, 50.0, "good", 40.0, "demand_discharge"),
        (32400, 50.0, 50.0, 50.0, "good", 40.0, "anti_reverse"),
        (32400, 300.0, 300.0, 50.0, "bad", 0.0, "invalid"),
    ]

    def scenario(host):
        host.hello()
        for index, (second, grid, demand, soc, quality,
                    want, reason) in enumerate(ticks):
            host.send({"id": 9100 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name, handle in handles.items():
                    args = host.expect_call(
                        "point_resolve", {"handle": handle, "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(f"resolve mismatch: {args!r}")
            values = {11: (grid, "good"), 12: (demand, "good"),
                      13: (soc, quality), 14: (float(second), "good")}
            for handle in (11, 12, 13, 14):
                value, point_quality = values[handle]
                args = host.expect_call("point_read", {
                    "value": {"float": value}, "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(f"read handle mismatch: {args!r}")
            args = host.expect_call("point_publish", {})
            sample = args.get("sample") or {}
            published = (sample.get("value") or {}).get("float")
            if args.get("handle") != 15 or published != want:
                raise HarnessError(
                    f"tick {index} publish {args!r}, want target {want}")
            args = host.expect_call("log", {})
            if f"reason={reason}" not in str(args.get("message", "")):
                raise HarnessError(f"tick {index} log mismatch: {args!r}")
            ack = host.recv()
            if ack.get("id") != 9100 + index or ack.get("ok") is not True:
                raise HarnessError(f"tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "iems-demand-control",
            ["catalog/seeds/iems-demand-control/iems_demand_control.c",
             "catalog/seeds/iems-demand-control/demand_control.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/iems-demand-control", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("iems-demand-control built, ran, 4 ticks asserted "
            "(valley charge / demand ramp / anti-reverse cap / "
            "bad-quality standby)")


# --------------------------------------------------------------------------
# taiqu-pack seed: single-window line loss / unbalance / PV / charging
# --------------------------------------------------------------------------

def run_taiqu_pack(root):
    input_names = ("TAIQU_SUPPLY_WH", "TAIQU_USER_WH", "TAIQU_IA_MA",
                   "TAIQU_IB_MA", "TAIQU_IC_MA", "TAIQU_PV_VOLTAGE_DV",
                   "TAIQU_PV_RATED_W", "TAIQU_BASE_LOAD_W",
                   "TAIQU_CHARGE_DEMAND_W")
    input_handles = {name: 11 + i for i, name in enumerate(input_names)}
    publish_names = (
        "app.taiqu-pack.loss_rate_permille",
        "app.taiqu-pack.unbalance_permille",
        "app.taiqu-pack.pv_limit_w",
        "app.taiqu-pack.pv_pf_permille",
        "app.taiqu-pack.charge_alloc_w",
        "app.taiqu-pack.status_code",
    )
    publish_handles = {name: 21 + i for i, name in enumerate(publish_names)}
    base_values = {
        "TAIQU_SUPPLY_WH": 100000.0,
        "TAIQU_USER_WH": 92000.0,
        "TAIQU_IA_MA": 120000.0,
        "TAIQU_IB_MA": 100000.0,
        "TAIQU_IC_MA": 80000.0,
        "TAIQU_PV_VOLTAGE_DV": 2300.0,
        "TAIQU_PV_RATED_W": 10000.0,
        "TAIQU_BASE_LOAD_W": 50000.0,
        "TAIQU_CHARGE_DEMAND_W": 30000.0,
    }
    # Independent hand-computed expectations from the taiqu-pack spec:
    # tick1: loss = (100000-92000)*1000/100000 = 80;
    #        unbalance 120/100/80 A -> 200 permille;
    #        PV V=2300 <= V1=2420 -> limit 10000 W, V<=2350 -> pf 1000;
    #        cap = 100000*900/1000 = 90000, avail = 90000-50000 = 40000,
    #        alloc = min(30000, 40000) = 30000; status 0.
    # tick2: same loss/unbalance; V=2475 -> 10000*(2530-2475)/110 = 5000 W,
    #        V>2420 -> pf -950; base=70000 -> avail=20000 < demand 30000
    #        -> alloc 20000; status 0.
    # tick3: any input quality bad -> status=1 and the other five 0.
    ticks = [
        ({}, None, [80.0, 200.0, 10000.0, 1000.0, 30000.0, 0.0], "ok"),
        ({"TAIQU_PV_VOLTAGE_DV": 2475.0, "TAIQU_BASE_LOAD_W": 70000.0},
         None, [80.0, 200.0, 5000.0, -950.0, 20000.0, 0.0], "ok"),
        ({}, "TAIQU_IA_MA", [0.0, 0.0, 0.0, 0.0, 0.0, 1.0], "invalid"),
    ]

    def scenario(host):
        host.hello()
        for index, (overrides, bad_tag, wants, reason) in enumerate(ticks):
            values = dict(base_values)
            values.update(overrides)
            host.send({"id": 9200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"taiqu-pack input resolve mismatch: {args!r}")
                for name in publish_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": publish_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"taiqu-pack publish resolve mismatch: {args!r}")
            for name in input_names:
                quality = "bad" if name == bad_tag else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": values[name]},
                    "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"taiqu-pack read handle mismatch: {args!r}")
            for name, want in zip(publish_names, wants):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                got = (sample.get("value") or {}).get("float")
                if args.get("handle") != publish_handles[name] \
                        or got != want:
                    raise HarnessError(
                        f"taiqu-pack tick {index} publish {name} mismatch: "
                        f"{args!r} (want {want})")
                if sample.get("quality") != "good":
                    raise HarnessError(
                        f"taiqu-pack tick {index} publish quality: {args!r}")
            args = host.expect_call("log", {})
            if f"reason={reason}" not in str(args.get("message", "")):
                raise HarnessError(
                    f"taiqu-pack tick {index} log mismatch: {args!r}")
            ack = host.recv()
            if ack.get("id") != 9200 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"taiqu-pack tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "taiqu-pack",
            ["catalog/seeds/taiqu-pack/taiqu_pack_app.c",
             "catalog/seeds/taiqu-pack/taiqu_pack.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/taiqu-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("taiqu-pack built, ran, 3 ticks asserted "
            "(loss=80 permille, unbalance=200, PV 10000/1000 and "
            "5000/-950, charging 30000/20000 W, bad-quality "
            "fail-closed status=1; fake host, not real hardware)")


# --------------------------------------------------------------------------
# TypeScript script-profile seed: strip main.ts -> embedded QuickJS host
# --------------------------------------------------------------------------

def _load_ts_strip(root):
    path = os.path.join(root, "tools", "ts_eapp_strip.py")
    if not os.path.isfile(path):
        raise HarnessError(f"TypeScript strip tool missing: {path}")
    spec = importlib.util.spec_from_file_location("edgec_ts_eapp_strip", path)
    if spec is None or spec.loader is None:
        raise HarnessError(f"cannot load TypeScript strip tool: {path}")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def run_ts_quickjs(root, manifest_rel):
    """Strip main.ts, verify entry_sha256, build host+fake host, run and assert."""
    root = os.path.abspath(root)
    manifest_path = (manifest_rel if os.path.isabs(manifest_rel)
                     else os.path.join(root, manifest_rel))
    if not os.path.isfile(manifest_path):
        raise HarnessError(f"ts-quickjs-run manifest missing: {manifest_rel}")
    try:
        with open(manifest_path, encoding="utf-8") as handle:
            manifest = json.load(handle)
    except (OSError, json.JSONDecodeError) as exc:
        raise HarnessError(f"ts-quickjs-run manifest unreadable: {exc}")
    if manifest.get("execution_profile") != "script":
        raise HarnessError(
            "ts-quickjs-run requires execution_profile 'script', got "
            f"{manifest.get('execution_profile')!r}"
        )
    entry = str(manifest.get("entry", ""))
    if not entry.endswith(".js"):
        raise HarnessError(
            f"script profile entry must be the stripped .js product, got {entry!r}"
        )
    source_name = entry[:-3] + ".ts"
    source_path = os.path.join(os.path.dirname(manifest_path), source_name)
    if not os.path.isfile(source_path):
        raise HarnessError(f"TypeScript source missing: {source_path}")
    with open(source_path, encoding="utf-8") as handle:
        ts_source = handle.read()
    tool = _load_ts_strip(root)
    try:
        js_source = tool.strip_types(ts_source)
    except Exception as exc:
        raise HarnessError(f"ts_eapp_strip failed on {source_name}: {exc}")
    digest = hashlib.sha256(js_source.encode("utf-8")).hexdigest()
    declared = str(manifest.get("entry_sha256", ""))
    if declared != digest:
        raise HarnessError(
            "entry_sha256 must be the SHA-256 of the stripped JS product: "
            f"manifest={declared!r} stripped={digest!r}"
        )
    quickjs_header = os.path.join(root, ".local/linux-x86_64/include/quickjs/quickjs.h")
    quickjs_lib = os.path.join(root, ".local/linux-x86_64/lib/libquickjs.a")
    for prereq in (quickjs_header, quickjs_lib):
        if not os.path.isfile(prereq):
            raise HarnessError(f"QuickJS prerequisite missing: {prereq}")
    host_src = os.path.join(root, "components/data_plane/script_eapp_host/src/script_eapp_host.c")
    fake_src = os.path.join(root, "examples/extension_apps/lang/ts/fake_host.c")
    for src in (host_src, fake_src):
        if not os.path.isfile(src):
            raise HarnessError(f"ts-quickjs-run source missing: {src}")
    gcc = _tool("gcc")
    with tempfile.TemporaryDirectory() as tmp:
        js_path = os.path.join(tmp, "main.js")
        with open(js_path, "w", encoding="utf-8", newline="") as handle:
            handle.write(js_source)
        exe = os.path.join(tmp, "ts_fake_host")
        _run_build([
            gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_DEFAULT_SOURCE",
            f"-I{root}/components/data_plane/script_eapp_host/include",
            "-isystem", f"{root}/.local/linux-x86_64/include",
            host_src, fake_src, quickjs_lib, "-lm", "-ldl", "-o", exe,
        ])
        proc = subprocess.run([exe, js_path], capture_output=True,
                              text=True, timeout=30)
        if proc.returncode != 0:
            raise HarnessError(
                f"ts fake host failed rc={proc.returncode}: "
                f"{proc.stdout.strip()} {proc.stderr.strip()}"
            )
        line = proc.stdout.strip().splitlines()[-1] if proc.stdout.strip() else ""
        # Independent expectation from the seed spec: (220.0+221.0+220.5+222.5)/4 = 221.0.
        if "ts-quickjs-run: published=221.0 reads=4 logs=1 health=1" not in proc.stdout:
            raise HarnessError(
                f"ts-quickjs-run assertion missing (got {line!r})"
            )
    return (f"lang-ts stripped {source_name} (sha256 {digest[:12]}...), "
            f"built QuickJS host + fake host, ran: {line}")
# waveform-pq seed: 6ch stream_pull -> FFT harmonics/THD + IEEE 1159 events
# --------------------------------------------------------------------------

def run_waveform_pq(root):
    input_names = ("WAVE_VA", "WAVE_VB", "WAVE_VC",
                   "WAVE_IA", "WAVE_IB", "WAVE_IC")
    input_handles = {name: 21 + i for i, name in enumerate(input_names)}
    publish_handles = {"thd": 31, "freq": 32, "unbal": 33, "event": 34}
    publish_names = (
        ("app.waveform-pq.thd_v_pct", 31),
        ("app.waveform-pq.freq_hz", 32),
        ("app.waveform-pq.unbalance_v_pct", 33),
        ("app.waveform-pq.event_code", 34),
    )
    fs = 12800.0
    sqrt2 = math.sqrt(2.0)
    # Cursors are unique per record and strictly monotonic (1..N).  The six
    # channel records of one frame share ts_ms; here ts_ms is the frame
    # sequence number (demo convention; real devices report sample time),
    # and the app passes seq = ts_ms to the core so a missing frame leaves a
    # ts_ms gap.  Records are emitted in cursor order, six per frame.
    records = []

    def add_frame(frame_seq, values, quality="good"):
        for ch, name in enumerate(input_names):
            records.append({
                "cursor": len(records) + 1,
                "handle": input_handles[name],
                "ts_ms": frame_seq,
                "sample": {
                    "value": {"float": float(values[ch])},
                    "quality": quality,
                },
            })

    def make_values(n_global, va_scale):
        t = n_global / fs
        w = 2.0 * math.pi * 50.0 * t
        va = va_scale * 220.0 * sqrt2 * (
            math.cos(w) + 0.10 * math.cos(5.0 * w + 0.7))
        vb = 220.0 * sqrt2 * math.cos(w - 2.0 * math.pi / 3.0)
        vc = 220.0 * sqrt2 * math.cos(w + 2.0 * math.pi / 3.0)
        ia = 5.0 * sqrt2 * math.cos(w)
        ib = 5.0 * sqrt2 * math.cos(w - 2.0 * math.pi / 3.0)
        ic = 5.0 * sqrt2 * math.cos(w + 2.0 * math.pi / 3.0)
        return [va, vb, vc, ia, ib, ic]

    def expect_resolve(host, name, handle):
        args = host.expect_call("point_resolve",
                                {"handle": handle, "access": "rw"})
        if args.get("name") != name:
            raise HarnessError(
                f"waveform-pq resolve mismatch: {args!r} (want {name})")

    def expect_publish(host, handle, label, lo, hi=None):
        args = host.expect_call("point_publish", {})
        sample = args.get("sample") or {}
        value = (sample.get("value") or {}).get("float")
        if args.get("handle") != handle or sample.get("quality") != "good" \
                or not isinstance(value, (int, float)):
            raise HarnessError(
                f"waveform-pq publish {label} mismatch: {args!r}")
        if hi is None:
            if abs(value - lo) > 1e-9:
                raise HarnessError(
                    f"waveform-pq publish {label}: {value!r}, want {lo}")
        elif not (lo <= value <= hi):
            raise HarnessError(
                f"waveform-pq publish {label}: {value!r} not in [{lo},{hi}]")
        return value

    def kv_parse(text):
        out = {}
        for token in text.split():
            if "=" in token:
                key, value = token.split("=", 1)
                out[key] = value
        return out

    def expect_log(host, want_event_code, freq_lo, freq_hi, thd_lo, thd_hi):
        args = host.expect_call("log", {})
        msg = str(args.get("message", ""))
        if "waveform-pq" not in msg or "f1=" not in msg or "thd_v=" not in msg:
            raise HarnessError(f"waveform-pq log mismatch: {args!r}")
        if f"event_code={want_event_code}" not in msg:
            raise HarnessError(
                f"waveform-pq log event_code mismatch: {args!r}")
        fields = {}
        for token in msg.split():
            if token.startswith("f1=") and token.endswith("Hz"):
                fields["f1"] = float(token[3:-2])
            elif token.startswith("thd_v=") and token.endswith("%"):
                fields["thd_v"] = float(token[6:-1])
        if "f1" not in fields or not (freq_lo <= fields["f1"] <= freq_hi):
            raise HarnessError(f"waveform-pq log f1 out of range: {msg!r}")
        if "thd_v" not in fields or not (thd_lo <= fields["thd_v"] <= thd_hi):
            raise HarnessError(f"waveform-pq log thd out of range: {msg!r}")
        return msg

    def expect_alarm_sag(host):
        args = host.expect_call("alarm_raise", {})
        detail = str(args.get("detail", ""))
        if args.get("code") != "waveform_pq_event":
            raise HarnessError(f"alarm code mismatch: {args!r}")
        if args.get("severity") != "warn":
            raise HarnessError(f"alarm severity mismatch: {args!r}")
        if len(detail) >= 128:
            raise HarnessError(
                f"alarm detail too long ({len(detail)}): {detail!r}")
        fields = kv_parse(detail)
        if fields.get("type") != "sag" or fields.get("phase") != "A":
            raise HarnessError(f"alarm detail type/phase mismatch: {detail!r}")
        if fields.get("category") != "instantaneous":
            raise HarnessError(f"alarm detail category mismatch: {detail!r}")
        if fields.get("capture") != "1":
            raise HarnessError(f"alarm detail capture mismatch: {detail!r}")
        try:
            extreme = float(fields["extreme_pu"])
            cycles = float(fields["duration_cycles"])
        except (KeyError, ValueError) as exc:
            raise HarnessError(
                f"alarm detail fields missing: {detail!r}") from exc
        if abs(extreme - 0.5) > 0.03:
            raise HarnessError(
                f"alarm extreme_pu {extreme} not ~0.5: {detail!r}")
        if abs(cycles - 6.0) > 1.0:
            raise HarnessError(
                f"alarm duration_cycles {cycles} not ~6: {detail!r}")
        return detail

    def serve_stream(host):
        """Answer stream_pull until empty; returns number of pull calls."""
        pulls = 0
        while True:
            request = host.recv()
            if request.get("fn") != "stream_pull":
                raise HarnessError(
                    f"waveform-pq expected stream_pull, got {request!r}")
            args = request.get("args") or {}
            after = args.get("after_cursor")
            limit = args.get("limit")
            if not isinstance(after, int) or after < 0 or limit != 64:
                raise HarnessError(
                    f"waveform-pq bad stream_pull args: {request!r}")
            # Record index == cursor - 1, so records after_cursor.. are the
            # batch with cursor > after_cursor.
            batch = records[after:after + limit]
            if batch and batch[0]["cursor"] != after + 1:
                raise HarnessError(
                    f"waveform-pq cursor gap: {batch[0]['cursor']} != {after + 1}")
            host.calls.append(request)
            host.send({"id": request.get("id"), "ok": True,
                       "result": {"records": batch}})
            pulls += 1
            if not batch:
                break
        return pulls

    def expect_ack(host, cursor):
        args = host.expect_call("stream_ack", {})
        if args.get("cursor") != cursor:
            raise HarnessError(
                f"waveform-pq stream_ack cursor {args.get('cursor')!r} "
                f"!= {cursor}")

    def scenario(host):
        host.hello()

        # tick1: 1024 frames = one 80 ms window, Va = 50 Hz + 5th 10%,
        # balanced three-phase voltages and currents.
        for n in range(1024):
            add_frame(n + 1, make_values(n, 1.0))
        host.send({"id": 9100, "fn": "app_on_event", "args": {"kind": "tick"}})
        for name in input_names:
            expect_resolve(host, name, input_handles[name])
        for name, handle in publish_names:
            expect_resolve(host, name, handle)
        pulls1 = serve_stream(host)
        expect_publish(host, publish_handles["thd"], "tick1 thd", 9.5, 10.5)
        expect_publish(host, publish_handles["freq"], "tick1 freq", 49.9, 50.1)
        expect_publish(host, publish_handles["unbal"], "tick1 unbal", 0.0, 0.1)
        expect_publish(host, publish_handles["event"], "tick1 event_code", 0.0)
        expect_log(host, 0, 49.9, 50.1, 9.5, 10.5)
        expect_ack(host, 6144)
        ack = host.recv()
        if ack.get("id") != 9100 or ack.get("ok") is not True:
            raise HarnessError(f"waveform-pq tick1 ack mismatch: {ack!r}")

        # tick2: 1 cycle normal + 6 cycles Va 0.5 pu sag + 4 cycles recovery
        # = 11 cycles = 2816 frames (ts_ms 1025..3840), records 6145..23040.
        sag_start = 256
        sag_end = 256 + 6 * 256
        for i in range(2816):
            va_scale = 0.5 if sag_start <= i < sag_end else 1.0
            add_frame(1025 + i, make_values(1024 + i, va_scale))
        host.send({"id": 9101, "fn": "app_on_event", "args": {"kind": "tick"}})
        pulls2 = serve_stream(host)
        # Window ending at frame 2048: 1 normal + 3 sag cycles.
        thd2a = expect_publish(host, publish_handles["thd"], "tick2a thd",
                               0.0, 100.0)
        freq2a = expect_publish(host, publish_handles["freq"], "tick2a freq",
                                49.5, 50.5)
        unbal2a = expect_publish(host, publish_handles["unbal"],
                                 "tick2a unbal", 3.0, 40.0)
        expect_publish(host, publish_handles["event"], "tick2a event_code", 0.0)
        expect_log(host, 0, 49.5, 50.5, 0.0, 100.0)
        # Event completes at frame 3072 (also a window boundary): alarm first.
        detail = expect_alarm_sag(host)
        # Window ending at frame 3072: 3 sag + 1 normal recovery cycle.
        thd2b = expect_publish(host, publish_handles["thd"], "tick2b thd",
                               0.0, 100.0)
        freq2b = expect_publish(host, publish_handles["freq"], "tick2b freq",
                                49.5, 50.5)
        unbal2b = expect_publish(host, publish_handles["unbal"],
                                 "tick2b unbal", 3.0, 40.0)
        expect_publish(host, publish_handles["event"], "tick2b event_code", 1.0)
        expect_log(host, 1, 49.5, 50.5, 0.0, 100.0)
        expect_ack(host, 23040)
        ack = host.recv()
        if ack.get("id") != 9101 or ack.get("ok") is not True:
            raise HarnessError(f"waveform-pq tick2 ack mismatch: {ack!r}")
        host.app_stop()
        if pulls1 != 97 or pulls2 != 265:
            raise HarnessError(
                f"waveform-pq pull count mismatch: {pulls1}/{pulls2} "
                f"(want 97/265)")
        print(f"waveform-pq evidence: pulls={pulls1}/{pulls2} "
              f"t2_freq={freq2a:.2f}/{freq2b:.2f} "
              f"t2_thd={thd2a:.1f}/{thd2b:.1f} "
              f"t2_unbal={unbal2a:.1f}/{unbal2b:.1f} detail='{detail}'")

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "waveform-pq",
            ["catalog/seeds/waveform-pq/waveform_pq_app.c",
             "catalog/seeds/waveform-pq/waveform_pq.c",
             "catalog/seeds/waveform-pq/waveform_comtrade.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/waveform-pq", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("waveform-pq built, ran, stream_pull grouped 6ch frames by "
            "ts_ms with monotonic per-record cursors; tick1 THD/freq/"
            "unbalance published; tick2 sag event alarmed with capture=1; "
            "stream_ack reached last cursor")


# --------------------------------------------------------------------------
# ess-pv-pack seed: 储能+光伏 four-tick assertion with carried state
# --------------------------------------------------------------------------

def run_ess_pv_pack(root):
    handles = {
        "GRID_KW": 21, "PV_KW": 22, "DEMAND_KW": 23,
        "SOC_PCT": 24, "PCS_ONLINE": 25,
        "app.ess-pv-pack.pcs_target_kw": 26,
        "app.ess-pv-pack.pv_limit_kw": 27,
        "app.ess-pv-pack.vpp_up_kw": 28,
        "app.ess-pv-pack.vpp_down_kw": 29,
    }
    resolve_order = [
        "GRID_KW", "PV_KW", "DEMAND_KW", "SOC_PCT", "PCS_ONLINE",
        "app.ess-pv-pack.pcs_target_kw", "app.ess-pv-pack.pv_limit_kw",
        "app.ess-pv-pack.vpp_up_kw", "app.ess-pv-pack.vpp_down_kw",
    ]
    read_order = (21, 22, 23, 24, 25)
    publish_order = (26, 27, 28, 29)
    # (grid, pv, demand, soc, online, soc_quality,
    #  (target, pv_limit, vpp_up, vpp_down), reason)
    ticks = [
        (500.0, 50.0, 480.0, 50.0, 1.0, "good",
         (50.0, 50.0, 50.0, 150.0), "demand_shave"),
        (-60.0, 200.0, 0.0, 50.0, 1.0, "good",
         (-70.0, 200.0, 0.0, 30.0), "anti_reverse_absorb"),
        (300.0, 80.0, 300.0, 50.0, 1.0, "bad",
         (0.0, 0.0, 0.0, 0.0), "invalid"),
        (-30.0, 100.0, 0.0, 50.0, 0.0, "good",
         (0.0, 60.0, 0.0, 0.0), "offline"),
    ]

    def scenario(host):
        host.hello()
        for index, (grid, pv, demand, soc, online, quality,
                    want_values, reason) in enumerate(ticks):
            host.send({"id": 9200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in resolve_order:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"ess-pv-pack resolve mismatch: "
                            f"{args.get('name')!r} != {name!r}")
            values = {
                21: (grid, "good"), 22: (pv, "good"),
                23: (demand, "good"), 24: (soc, quality),
                25: (online, "good"),
            }
            for handle in read_order:
                value, point_quality = values[handle]
                args = host.expect_call("point_read", {
                    "value": {"float": value}, "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(
                        f"tick {index} read handle {args.get('handle')!r} "
                        f"!= {handle}")
            for handle, want in zip(publish_order, want_values):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                published = (sample.get("value") or {}).get("float")
                if args.get("handle") != handle or \
                        not isinstance(published, (int, float)) or \
                        abs(published - want) > 1e-9:
                    raise HarnessError(
                        f"tick {index} publish {args!r}, want handle "
                        f"{handle} value {want}")
            args = host.expect_call("log", {})
            message = str(args.get("message", ""))
            if "ess-pv-pack" not in message or \
                    f"reason={reason}" not in message:
                raise HarnessError(
                    f"tick {index} log mismatch: {args!r} (want reason="
                    f"{reason})")
            ack = host.recv()
            if ack.get("id") != 9200 + index or ack.get("ok") is not True:
                raise HarnessError(f"tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "ess-pv-pack",
            ["catalog/seeds/ess-pv-pack/ess_pv_app.c",
             "catalog/seeds/ess-pv-pack/ess_pv.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/ess-pv-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("ess-pv-pack built, ran, 4 ticks asserted "
            "(demand shave / anti-reverse absorb / bad-quality invalid / "
            "offline PV curtail)")


# --------------------------------------------------------------------------
# ev-station-pack seed: 充电场站 three-tick assertion (fixed 02:00 demo)
# --------------------------------------------------------------------------

def run_ev_station_pack(root):
    read_names = ("EV_TRANSFORMER_CAPACITY_W", "EV_OTHER_LOAD_W")
    publish_names = (
        "app.ev-station-pack.total_alloc_w",
        "app.ev-station-pack.total_energy_wh",
        "app.ev-station-pack.vpp_up_w",
        "app.ev-station-pack.vpp_down_w",
    )
    read_handles = {name: 4101 + i for i, name in enumerate(read_names)}
    publish_handles = {name: 4111 + i for i, name in enumerate(publish_names)}
    # Hand-derived expectations (3 piles brand-b-dc60kw, req 50000/30000/
    # 10000 W, guarantee 5000 W each, margin 5000 W, fixed 02:00 valley 100%):
    # tick1 cap 85000 other 20000: raw=60000, available=60000; guarantee
    #   15000, residual 75000, 45000 distributed -> alloc 32000/20000/8000 =
    #   60000; up=27000+15000+3000=45000, down=min(75000,60000-60000)=0.
    # tick2 other 60000: raw=85000-60000-5000=20000 -> available 20000;
    #   guarantees 15000 + 5000 residual (3000/1666/333 +1 leftover) =
    #   20000; up=20000-15000=5000, down=min(residual,20000-20000)=0.
    # tick3 bad quality on EV_OTHER_LOAD_W: fail-safe all four 0.
    # No StopTransaction is synthesized, so total_energy_wh stays 0.
    ticks = [
        (85000.0, 20000.0, "good",
         (60000.0, 0.0, 45000.0, 0.0), "ok"),
        (85000.0, 60000.0, "good",
         (20000.0, 0.0, 5000.0, 0.0), "ok"),
        (85000.0, 20000.0, "bad",
         (0.0, 0.0, 0.0, 0.0), "invalid"),
    ]

    def scenario(host):
        host.hello()
        for index, (capacity, other, other_quality, want_values,
                    reason) in enumerate(ticks):
            host.send({"id": 4100 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in read_names + publish_names:
                    handle = read_handles.get(name, publish_handles.get(name))
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": handle, "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"ev-station-pack resolve mismatch: "
                            f"{args.get('name')!r} != {name!r}")
            values = {
                read_handles["EV_TRANSFORMER_CAPACITY_W"]: (capacity, "good"),
                read_handles["EV_OTHER_LOAD_W"]: (other, other_quality),
            }
            for name in read_names:
                handle = read_handles[name]
                value, quality = values[handle]
                args = host.expect_call("point_read", {
                    "value": {"float": float(value)}, "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(
                        f"tick {index} read handle {args.get('handle')!r} "
                        f"!= {handle}")
            for name, want in zip(publish_names, want_values):
                handle = publish_handles[name]
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                published = (sample.get("value") or {}).get("float")
                if args.get("handle") != handle or \
                        not isinstance(published, (int, float)) or \
                        abs(published - want) > 1e-9:
                    raise HarnessError(
                        f"tick {index} publish {args!r}, want handle "
                        f"{handle} value {want}")
            args = host.expect_call("log", {})
            message = str(args.get("message", ""))
            if "ev-station-pack" not in message or \
                    f"reason={reason}" not in message:
                raise HarnessError(
                    f"tick {index} log mismatch: {args!r} (want reason="
                    f"{reason})")
            ack = host.recv()
            if ack.get("id") != 4100 + index or ack.get("ok") is not True:
                raise HarnessError(f"tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "ev-station-pack",
            ["catalog/seeds/ev-station-pack/ev_station_app.c",
             "catalog/seeds/ev-station-pack/ev_station.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/ev-station-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("ev-station-pack built, ran, 3 ticks asserted "
            "(normal 60000/45000 VPP, low-headroom boundary 20000/5000, "
            "bad-quality fail-safe zero)")


# --------------------------------------------------------------------------
# coldchain-pack seed: 冷库群控 three-tick assertion (2-room packed demo)
# --------------------------------------------------------------------------

def run_coldchain_pack(root):
    read_names = (
        "COLDCHAIN_TARIFF", "COLDCHAIN_ROOM_TEMP_DC",
        "COLDCHAIN_DOOR_MASK", "COLDCHAIN_FAULT_MASK",
        "COLDCHAIN_VALID_MASK",
    )
    publish_names = (
        "app.coldchain-pack.run_mask",
        "app.coldchain-pack.defrost_mask",
        "app.coldchain-pack.alarm_high_mask",
        "app.coldchain-pack.degraded_mask",
        "app.coldchain-pack.running_count",
        "app.coldchain-pack.excursion_total_s",
    )
    read_handles = {name: 4201 + i for i, name in enumerate(read_names)}
    publish_handles = {name: 4211 + i for i, name in enumerate(publish_names)}

    def pack_temps(t0, t1):
        return float((t0 & 0xFFFF) | ((t1 & 0xFFFF) << 16))

    # Fixed config: 2 rooms, setpoint 20, band 10 (start > 30), alarm_high 80,
    # max_running 1, max_starts 1, alarm_delay 300, door_grace 600, dt 60 s.
    # tick1 FLAT temps [50,40]: both > 30 demand; excess 20 vs 10 -> room0
    #   starts -> run_mask 1, running_count 1, excursion 0.
    # tick2 FLAT temps [90,20]: room0 running, 90 > 80 -> excursion +60,
    #   continuous 60 <= 300 -> alarm still 0; room1 in band 10..30 no demand.
    # tick3 bad quality on COLDCHAIN_VALID_MASK: all rooms sensor bad ->
    #   compressors/defrost off, degraded bits 0b11=3, excursion_total kept 60.
    ticks = [
        (
            {"COLDCHAIN_TARIFF": (1.0, "good"),
             "COLDCHAIN_ROOM_TEMP_DC": (pack_temps(50, 40), "good"),
             "COLDCHAIN_DOOR_MASK": (0.0, "good"),
             "COLDCHAIN_FAULT_MASK": (0.0, "good"),
             "COLDCHAIN_VALID_MASK": (3.0, "good")},
            (1.0, 0.0, 0.0, 0.0, 1.0, 0.0), "ok",
        ),
        (
            {"COLDCHAIN_TARIFF": (1.0, "good"),
             "COLDCHAIN_ROOM_TEMP_DC": (pack_temps(90, 20), "good"),
             "COLDCHAIN_DOOR_MASK": (0.0, "good"),
             "COLDCHAIN_FAULT_MASK": (0.0, "good"),
             "COLDCHAIN_VALID_MASK": (3.0, "good")},
            (1.0, 0.0, 0.0, 0.0, 1.0, 60.0), "ok",
        ),
        (
            {"COLDCHAIN_TARIFF": (1.0, "good"),
             "COLDCHAIN_ROOM_TEMP_DC": (pack_temps(90, 20), "good"),
             "COLDCHAIN_DOOR_MASK": (0.0, "good"),
             "COLDCHAIN_FAULT_MASK": (0.0, "good"),
             "COLDCHAIN_VALID_MASK": (3.0, "bad")},
            (0.0, 0.0, 0.0, 3.0, 0.0, 60.0), "invalid",
        ),
    ]

    def scenario(host):
        host.hello()
        for index, (values, want_values, status) in enumerate(ticks):
            host.send({"id": 4200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in read_names + publish_names:
                    handle = read_handles.get(name, publish_handles.get(name))
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": handle, "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"coldchain-pack resolve mismatch: "
                            f"{args.get('name')!r} != {name!r}")
            for name in read_names:
                handle = read_handles[name]
                value, quality = values[name]
                args = host.expect_call("point_read", {
                    "value": {"float": float(value)}, "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(
                        f"tick {index} read handle {args.get('handle')!r} "
                        f"!= {handle}")
            for name, want in zip(publish_names, want_values):
                handle = publish_handles[name]
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                published = (sample.get("value") or {}).get("float")
                if args.get("handle") != handle or \
                        not isinstance(published, (int, float)) or \
                        abs(published - want) > 1e-9:
                    raise HarnessError(
                        f"tick {index} publish {args!r}, want handle "
                        f"{handle} value {want}")
            args = host.expect_call("log", {})
            message = str(args.get("message", ""))
            if "coldchain-pack" not in message or \
                    f"status={status}" not in message:
                raise HarnessError(
                    f"tick {index} log mismatch: {args!r} (want status="
                    f"{status})")
            ack = host.recv()
            if ack.get("id") != 4200 + index or ack.get("ok") is not True:
                raise HarnessError(f"tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "coldchain-pack",
            ["catalog/seeds/coldchain-pack/coldchain_app.c",
             "catalog/seeds/coldchain-pack/coldchain.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/coldchain-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("coldchain-pack built, ran, 3 ticks asserted "
            "(rotation start, excursion 60 without alarm, bad-quality "
            "sensor-bad degraded)")


# --------------------------------------------------------------------------
# irrigation-pack seed: 农业灌溉 five-tick assertion (4-zone packed demo)
# --------------------------------------------------------------------------

def run_irrigation_pack(root):
    read_names = (
        "IRRIGATION_MOISTURE_DP", "IRRIGATION_VALID_MASK",
        "IRRIGATION_VALVE_FAULT_MASK", "IRRIGATION_PUMP_FAULT",
        "IRRIGATION_RAIN_DMM", "IRRIGATION_AIR_TEMP_DC",
        "IRRIGATION_PV_POWER_W", "IRRIGATION_FORECAST_RAIN",
    )
    publish_names = (
        "app.irrigation-pack.valve_mask",
        "app.irrigation-pack.pump_on",
        "app.irrigation-pack.running_count",
        "app.irrigation-pack.degraded_mask",
        "app.irrigation-pack.alarm_mask",
        "app.irrigation-pack.volume_total_l",
        "app.irrigation-pack.pv_energy_wh",
    )
    read_handles = {name: 4301 + i for i, name in enumerate(read_names)}
    publish_handles = {name: 4311 + i for i, name in enumerate(publish_names)}

    def pack_moisture(vals):
        packed = 0
        for i, m in enumerate(vals):
            packed |= (m & 0x3FF) << (10 * i)
        return float(packed)

    # Default config (4 zones, start 300, stop 600, confirm 3, max_concurrent
    # 2, max_starts 1, min_on 60, min_off 300, flow 20 L/min, pv_min 800,
    # pump_rated 1500, no_rise_timeout 600), dt = 60 s, PV = 900 W, air 25 C.
    # tick1/2/3 all zones moisture 100 (<300): confirm 1, 2, 3 -> on tick3
    #   demand latches; tie-break from cursor 0 picks zone0 -> valve 0b0001,
    #   pump on, running 1; water 20 L/min * 60 s = 20 L; PV 900*60/3600 = 15 Wh.
    # tick4 valve fault zone1 (degraded 0b0010); zone0 keeps running, cursor 1
    #   tie picks zone2 -> valve 0b0101, running 2, water 40+20=60 L,
    #   PV 15+15=30 Wh.
    # tick5 bad quality on MOISTURE: fail-safe valid_mask=0 -> all four zones
    #   sensor bad, valves closed, pump off, degraded 0b1111; volume/energy kept.
    moist = pack_moisture([100, 100, 100, 100])

    def tick_values(moisture_quality, valve_fault):
        return {
            "IRRIGATION_MOISTURE_DP": (moist, moisture_quality),
            "IRRIGATION_VALID_MASK": (15.0, "good"),
            "IRRIGATION_VALVE_FAULT_MASK": (float(valve_fault), "good"),
            "IRRIGATION_PUMP_FAULT": (0.0, "good"),
            "IRRIGATION_RAIN_DMM": (0.0, "good"),
            "IRRIGATION_AIR_TEMP_DC": (250.0, "good"),
            "IRRIGATION_PV_POWER_W": (900.0, "good"),
            "IRRIGATION_FORECAST_RAIN": (0.0, "good"),
        }

    ticks = [
        (tick_values("good", 0), (0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
         "ok"),
        (tick_values("good", 0), (0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
         "ok"),
        (tick_values("good", 0), (1.0, 1.0, 1.0, 0.0, 0.0, 20.0, 15.0),
         "ok"),
        (tick_values("good", 2), (5.0, 1.0, 2.0, 2.0, 0.0, 60.0, 30.0),
         "ok"),
        (tick_values("bad", 0), (0.0, 0.0, 0.0, 15.0, 0.0, 60.0, 30.0),
         "invalid"),
    ]

    def scenario(host):
        host.hello()
        for index, (values, want_values, status) in enumerate(ticks):
            host.send({"id": 4300 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in read_names + publish_names:
                    handle = read_handles.get(name, publish_handles.get(name))
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": handle, "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"irrigation-pack resolve mismatch: "
                            f"{args.get('name')!r} != {name!r}")
            for name in read_names:
                handle = read_handles[name]
                value, quality = values[name]
                args = host.expect_call("point_read", {
                    "value": {"float": float(value)}, "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(
                        f"tick {index} read handle {args.get('handle')!r} "
                        f"!= {handle}")
            for name, want in zip(publish_names, want_values):
                handle = publish_handles[name]
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                published = (sample.get("value") or {}).get("float")
                if args.get("handle") != handle or \
                        not isinstance(published, (int, float)) or \
                        abs(published - want) > 1e-9:
                    raise HarnessError(
                        f"tick {index} publish {args!r}, want handle "
                        f"{handle} value {want}")
            args = host.expect_call("log", {})
            message = str(args.get("message", ""))
            if "irrigation-pack" not in message or \
                    f"status={status}" not in message:
                raise HarnessError(
                    f"tick {index} log mismatch: {args!r} (want status="
                    f"{status})")
            ack = host.recv()
            if ack.get("id") != 4300 + index or ack.get("ok") is not True:
                raise HarnessError(f"tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "irrigation-pack",
            ["catalog/seeds/irrigation-pack/irrigation_app.c",
             "catalog/seeds/irrigation-pack/irrigation.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/irrigation-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("irrigation-pack built, ran, 5 ticks asserted "
            "(confirm 3 -> zone0 start 20 L/15 Wh, valve-fault degraded "
            "and zone2 start 60 L/30 Wh, bad-quality fail-safe)")


# --------------------------------------------------------------------------
# mining-oilgas-pack seed: 油气/矿山 three-tick assertion
# --------------------------------------------------------------------------

def run_mining_oilgas_pack(root):
    read_names = (
        "PUMPJACK_KW", "COMPRESSOR_KW", "VENT_FAN_KW",
        "CH4_PCT_LEL", "H2S_PPM",
    )
    publish_names = (
        "app.mining-oilgas-pack.total_kw",
        "app.mining-oilgas-pack.energy_kwh",
        "app.mining-oilgas-pack.peak_kw",
        "app.mining-oilgas-pack.headroom_kw",
        "app.mining-oilgas-pack.shed_advisory_kw",
        "app.mining-oilgas-pack.gas_alarm_level",
    )
    read_handles = {name: 4401 + i for i, name in enumerate(read_names)}
    publish_handles = {name: 4411 + i for i, name in enumerate(publish_names)}

    # Default config (cap 120 kW, CH4 warn/alarm 20/40 %LEL, H2S warn/alarm
    # 10/20 ppm), dt = 60 s, all loads/gas online when reads are good.
    # tick1 20+30+10 = 60 kW -> energy 60*60/3600 = 1 kWh, peak 60,
    #   headroom 120-60=60, shed 0; CH4 15<20, H2S 5<10 -> gas level 0.
    # tick2 60+80+40 = 180 kW -> energy 1 + 180/60 = 4 kWh, peak 180,
    #   headroom 120-180=-60, shed advisory 60;
    #   CH4 40 >= alarm 40 -> level 2, H2S 10 >= warn 10 -> level 1 -> overall 2.
    # tick3 bad quality on H2S_PPM -> inputs_valid false -> fail-closed:
    #   total/headroom/shed 0, gas level 3 unknown, energy 4 and peak 180 frozen.
    ticks = [
        (
            {"PUMPJACK_KW": (20.0, "good"),
             "COMPRESSOR_KW": (30.0, "good"),
             "VENT_FAN_KW": (10.0, "good"),
             "CH4_PCT_LEL": (15.0, "good"),
             "H2S_PPM": (5.0, "good")},
            (60.0, 1.0, 60.0, 60.0, 0.0, 0.0), "ok",
        ),
        (
            {"PUMPJACK_KW": (60.0, "good"),
             "COMPRESSOR_KW": (80.0, "good"),
             "VENT_FAN_KW": (40.0, "good"),
             "CH4_PCT_LEL": (40.0, "good"),
             "H2S_PPM": (10.0, "good")},
            (180.0, 4.0, 180.0, -60.0, 60.0, 2.0), "ok",
        ),
        (
            {"PUMPJACK_KW": (60.0, "good"),
             "COMPRESSOR_KW": (80.0, "good"),
             "VENT_FAN_KW": (40.0, "good"),
             "CH4_PCT_LEL": (40.0, "good"),
             "H2S_PPM": (10.0, "bad")},
            (0.0, 4.0, 180.0, 0.0, 0.0, 3.0), "invalid",
        ),
    ]

    def scenario(host):
        host.hello()
        for index, (values, want_values, reason) in enumerate(ticks):
            host.send({"id": 4400 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in read_names + publish_names:
                    handle = read_handles.get(name, publish_handles.get(name))
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": handle, "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"mining-oilgas-pack resolve mismatch: "
                            f"{args.get('name')!r} != {name!r}")
            for name in read_names:
                handle = read_handles[name]
                value, quality = values[name]
                args = host.expect_call("point_read", {
                    "value": {"float": float(value)}, "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(
                        f"tick {index} read handle {args.get('handle')!r} "
                        f"!= {handle}")
            for name, want in zip(publish_names, want_values):
                handle = publish_handles[name]
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                published = (sample.get("value") or {}).get("float")
                if args.get("handle") != handle or \
                        not isinstance(published, (int, float)) or \
                        abs(published - want) > 1e-9:
                    raise HarnessError(
                        f"tick {index} publish {args!r}, want handle "
                        f"{handle} value {want}")
            args = host.expect_call("log", {})
            message = str(args.get("message", ""))
            if "mining-oilgas-pack" not in message or \
                    f"reason={reason}" not in message:
                raise HarnessError(
                    f"tick {index} log mismatch: {args!r} (want reason="
                    f"{reason})")
            ack = host.recv()
            if ack.get("id") != 4400 + index or ack.get("ok") is not True:
                raise HarnessError(f"tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "mining-oilgas-pack",
            ["catalog/seeds/mining-oilgas-pack/mining_oilgas_app.c",
             "catalog/seeds/mining-oilgas-pack/mining_oilgas.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/mining-oilgas-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("mining-oilgas-pack built, ran, 3 ticks asserted "
            "(60 kW normal, 180 kW shed + alarm boundary, bad-quality "
            "fail-closed with frozen energy/peak)")


# --------------------------------------------------------------------------
# microgrid-pack seed: 园区微电网/源网荷储 six-tick assertion
# --------------------------------------------------------------------------

def run_microgrid_pack(root):
    input_names = (
        "PV_KW", "SOC_PCT", "ESS_ONLINE", "LOAD_CRITICAL_KW",
        "LOAD_TIER2_KW", "LOAD_TIER3_KW", "GRID_VOLTAGE_OK",
        "GRID_FREQ_OK", "PCC_BREAKER_CLOSED", "BUS_ENERGIZED",
    )
    output_names = (
        "app.microgrid-pack.mode_code",
        "app.microgrid-pack.ess_target_kw",
        "app.microgrid-pack.pv_limit_kw",
        "app.microgrid-pack.shed_kw",
        "app.microgrid-pack.pcc_target_kw",
        "app.microgrid-pack.vpp_up_kw",
        "app.microgrid-pack.vpp_down_kw",
    )
    handles = {name: 61 + i for i, name in enumerate(input_names)}
    handles.update(
        {name: 71 + i for i, name in enumerate(output_names)})
    resolve_order = [handles[name] for name in input_names]
    resolve_order += [handles[name] for name in output_names]
    read_order = [handles[name] for name in input_names]
    publish_order = [handles[name] for name in output_names]
    # (pv, soc, ess_online, lc, l2, l3, gv, gf, pcc, bus, soc_quality,
    #  (mode_code, ess_target, pv_limit, shed, pcc_target, vpp_up,
    #   vpp_down), mode_name, reason)
    ticks = [
        (200.0, 50.0, 1.0, 300.0, 100.0, 100.0, 1.0, 1.0, 1.0, 1.0,
         "good", (0.0, 0.0, 400.0, 0.0, 300.0, 400.0, 400.0),
         "grid_connected", "standby"),
        (200.0, 50.0, 1.0, 300.0, 100.0, 100.0, 0.0, 1.0, 1.0, 1.0,
         "good", (0.0, 0.0, 400.0, 0.0, 300.0, 400.0, 400.0),
         "grid_connected", "grid_disturbance_hold"),
        (200.0, 50.0, 1.0, 300.0, 100.0, 100.0, 0.0, 1.0, 1.0, 1.0,
         "good", (0.0, 0.0, 400.0, 0.0, 300.0, 400.0, 400.0),
         "grid_connected", "grid_disturbance_hold"),
        (200.0, 50.0, 1.0, 300.0, 100.0, 100.0, 0.0, 1.0, 1.0, 1.0,
         "good", (1.0, 200.0, 400.0, 100.0, 0.0, 0.0, 0.0),
         "islanded", "island_shed"),
        (200.0, 50.0, 1.0, 300.0, 100.0, 100.0, 1.0, 1.0, 1.0, 1.0,
         "good", (1.0, 200.0, 400.0, 100.0, 0.0, 0.0, 0.0),
         "islanded", "island_shed"),
        (200.0, 50.0, 1.0, 300.0, 100.0, 100.0, 1.0, 1.0, 1.0, 1.0,
         "bad", (1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
         "islanded", "invalid"),
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            (pv, soc, ess_online, lc, l2, l3, gv, gf, pcc, bus,
             soc_quality, want_values, mode_name, reason) = tick
            host.send({"id": 9200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for handle in resolve_order:
                    host.expect_call(
                        "point_resolve",
                        {"handle": handle, "access": "rw"})
            values = {
                handles["PV_KW"]: (pv, "good"),
                handles["SOC_PCT"]: (soc, soc_quality),
                handles["ESS_ONLINE"]: (ess_online, "good"),
                handles["LOAD_CRITICAL_KW"]: (lc, "good"),
                handles["LOAD_TIER2_KW"]: (l2, "good"),
                handles["LOAD_TIER3_KW"]: (l3, "good"),
                handles["GRID_VOLTAGE_OK"]: (gv, "good"),
                handles["GRID_FREQ_OK"]: (gf, "good"),
                handles["PCC_BREAKER_CLOSED"]: (pcc, "good"),
                handles["BUS_ENERGIZED"]: (bus, "good"),
            }
            for handle in read_order:
                value, point_quality = values[handle]
                args = host.expect_call("point_read", {
                    "value": {"float": value}, "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != handle:
                    raise HarnessError(
                        f"microgrid tick {index} read handle "
                        f"{args.get('handle')!r} != {handle}")
            for handle, want in zip(publish_order, want_values):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                published = (sample.get("value") or {}).get("float")
                if args.get("handle") != handle or \
                        not isinstance(published, (int, float)) or \
                        abs(published - want) > 1e-9:
                    raise HarnessError(
                        f"microgrid tick {index} publish {args!r}, want "
                        f"handle {handle} value {want}")
            args = host.expect_call("log", {})
            message = str(args.get("message", ""))
            if "microgrid-pack" not in message or \
                    f"mode={mode_name}" not in message or \
                    f"reason={reason}" not in message:
                raise HarnessError(
                    f"microgrid tick {index} log mismatch: {args!r} "
                    f"(want mode={mode_name} reason={reason})")
            ack = host.recv()
            if ack.get("id") != 9200 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"microgrid tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "microgrid-pack",
            ["catalog/seeds/microgrid-pack/microgrid_app.c",
             "catalog/seeds/microgrid-pack/microgrid.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/microgrid-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("microgrid-pack built, ran, 6 ticks asserted "
            "(grid standby -> disturbance hold x2 -> island transition "
            "island_shed -> island good-step hold -> bad-quality invalid "
            "with mode preserved)")


# --------------------------------------------------------------------------
# carbon-metering-pack: synthetic metering -> TOU/carbon -> MQTT QoS0 queue
# --------------------------------------------------------------------------

def run_carbon_metering_pack(root):
    base = 1798732800  # 2027-01-01 00:00 +08:00 (spec local day baseline)
    input_names = ("ELEC1_KWH", "ELEC2_KWH", "WATER_M3", "GAS_M3", "HEAT_GJ",
                   "EPOCH_S")
    input_handles = {name: 41 + i for i, name in enumerate(input_names)}
    output_names = (
        "app.carbon-metering-pack.carbon_kg_total",
        "app.carbon-metering-pack.elec_peak_kwh",
        "app.carbon-metering-pack.elec_flat_kwh",
        "app.carbon-metering-pack.elec_valley_kwh",
        "app.carbon-metering-pack.queued_reports",
        "app.carbon-metering-pack.dropped_reports",
    )
    output_handles = {name: 51 + i for i, name in enumerate(output_names)}

    # Bind then close a loopback port so ticks 1/2 connect-refuse fast; the
    # same port is later bound by MultiFakeBroker for tick 3 onward.
    probe = socket.socket()
    probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]
    probe.close()

    # Synthetic ticks; expected publish tuple follows output_names order:
    # (carbon_kg_total, elec_peak, elec_flat, elec_valley, queued, dropped).
    ticks = [
        {"local": 21600,
         "readings": (1000.0, 500.0, 100.0, 50.0, 10.0),
         "publish": (0.0, 0.0, 0.0, 0.0, 1.0, 0.0),
         "seq": "1", "carbon": 0.0, "queued": "1", "dropped": "0",
         "jump": "0", "clock": "0", "bad": "0", "sent": "0",
         "mqtt": "connect_failed"},
        {"local": 23400,
         "readings": (1010.0, 504.0, 102.0, 51.0, 10.2),
         "publish": (19.5, 0.0, 0.0, 14.0, 2.0, 0.0),
         "seq": "2", "carbon": 19.5, "queued": "2", "dropped": "0",
         "jump": "0", "clock": "0", "bad": "0", "sent": "0",
         "mqtt": "connect_failed"},
        {"local": 37800, "start_broker": True,
         "readings": (1030.0, 504.0, 103.0, 51.5, 10.2),
         "publish": (30.75, 20.0, 0.0, 14.0, 0.0, 0.0),
         "seq": "3", "carbon": 30.75, "queued": "0", "dropped": "0",
         "jump": "0", "clock": "0", "bad": "0", "sent": "3",
         "mqtt": "ok"},
        {"local": 39600,
         "readings": (99999.0, 504.0, 103.0, 51.5, 10.2),
         "publish": (30.75, 20.0, 0.0, 14.0, 0.0, 0.0),
         "seq": "4", "carbon": 30.75, "queued": "0", "dropped": "0",
         "jump": "1", "clock": "0", "bad": "0", "sent": "1",
         "mqtt": "ok"},
        {"local": 36000,
         "readings": (1035.0, 504.0, 103.0, 51.5, 10.2),
         "publish": (30.75, 20.0, 0.0, 14.0, 0.0, 0.0),
         "seq": "5", "carbon": 30.75, "queued": "0", "dropped": "0",
         "jump": "1", "clock": "5", "bad": "0", "sent": "1",
         "mqtt": "ok"},
    ]

    broker = None

    def scenario(host):
        nonlocal broker
        host.hello()
        for index, tick in enumerate(ticks):
            if tick.get("start_broker"):
                broker = MultiFakeBroker(port=port)
                broker.start()
            host.send({"id": 9200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"carbon resolve input mismatch: {args!r}")
                for name in output_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": output_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"carbon resolve output mismatch: {args!r}")
            readings = dict(zip(
                input_names[:5], tick["readings"]))
            readings["EPOCH_S"] = float(base + tick["local"])
            for name in input_names:
                args = host.expect_call("point_read", {
                    "value": {"float": readings[name]}, "quality": "good",
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"carbon read handle mismatch: {args!r}")
            for name, want in zip(output_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                value = (sample.get("value") or {}).get("float")
                if args.get("handle") != output_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(value, (int, float)) or \
                        abs(value - want) > 1e-6:
                    raise HarnessError(
                        f"tick {index + 1} publish {name} mismatch: "
                        f"{args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("carbon-metering-pack "):
                raise HarnessError(f"tick {index + 1} log mismatch: {args!r}")
            fields = {}
            for token in msg.split():
                if "=" in token:
                    key, value = token.split("=", 1)
                    fields[key] = value
            for key in ("seq", "carbon_kg", "queued", "dropped",
                        "rejected_jump", "rejected_clock", "rejected_bad",
                        "sent", "mqtt"):
                if key not in fields:
                    raise HarnessError(
                        f"tick {index + 1} log missing {key}: {msg!r}")
            if fields["seq"] != tick["seq"] or \
                    fields["queued"] != tick["queued"] or \
                    fields["dropped"] != tick["dropped"] or \
                    fields["rejected_jump"] != tick["jump"] or \
                    fields["rejected_clock"] != tick["clock"] or \
                    fields["rejected_bad"] != tick["bad"] or \
                    fields["sent"] != tick["sent"] or \
                    fields["mqtt"] != tick["mqtt"] or \
                    abs(float(fields["carbon_kg"]) - tick["carbon"]) > 1e-4:
                raise HarnessError(
                    f"tick {index + 1} log fields mismatch: {msg!r}")
            if index in (0, 1) and "reason" not in msg:
                raise HarnessError(
                    f"tick {index + 1} failed MQTT log lacks reason: {msg!r}")
            ack = host.recv()
            if ack.get("id") != 9200 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"tick {index + 1} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "carbon-metering-pack",
            ["catalog/seeds/carbon-metering-pack/carbon_metering_app.c",
             "catalog/seeds/carbon-metering-pack/carbon_metering.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/carbon-metering-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        try:
            run_app(
                root, [exe, "--fd", "{fd}"], scenario,
                env_extra={"EDGEC_CARBON_MQTT_HOST": "127.0.0.1",
                           "EDGEC_CARBON_MQTT_PORT": str(port),
                           "EDGEC_CARBON_MQTT_DISABLE": "0"})
        finally:
            if broker is not None:
                broker.stop()

    if broker is None:
        raise HarnessError("carbon-metering-pack broker was never started")
    if broker.error is not None:
        raise HarnessError(f"carbon fake broker: {broker.error}")
    if len(broker.connections) != 3:
        raise HarnessError(
            f"carbon expected 3 MQTT connections, got "
            f"{len(broker.connections)}")
    sizes = [len(conn["publishes"]) for conn in broker.connections]
    if sizes != [3, 1, 1]:
        raise HarnessError(
            f"carbon connection publish counts {sizes} != [3, 1, 1]")
    payloads = []
    for conn in broker.connections:
        if conn.get("proto") != "MQTT" or conn.get("level") != 4:
            raise HarnessError(f"carbon CONNECT mismatch: {conn!r}")
        if conn.get("client_id") != "edgec-carbon-metering-pack":
            raise HarnessError(f"carbon client_id mismatch: {conn!r}")
        for pub in conn["publishes"]:
            if pub.get("topic") != "edgec/carbon/report":
                raise HarnessError(f"carbon topic mismatch: {pub!r}")
            payloads.append(pub["payload"])
    if [p.get("seq") for p in payloads] != [1, 2, 3, 4, 5]:
        raise HarnessError(
            f"carbon seq order mismatch: {[p.get('seq') for p in payloads]}")
    for payload in payloads:
        if payload.get("schema") != "carbon-metering-pack/v1" or \
                payload.get("factor_source") != "placeholder-config" or \
                payload.get("dropped_reports") != 0:
            raise HarnessError(f"carbon payload header mismatch: {payload!r}")

    def check_num(payload, key, want):
        got = payload.get(key)
        if not isinstance(got, (int, float)) or abs(got - want) > 1e-4:
            raise HarnessError(
                f"carbon payload seq={payload.get('seq')} {key}={got!r}, "
                f"want {want}")

    p1, p2, p3, p4, p5 = payloads
    check_num(p1, "elec_total_kwh", 0.0)
    check_num(p1, "carbon_kg_total", 0.0)
    check_num(p2, "elec_valley_kwh", 14.0)
    check_num(p2, "elec_flat_kwh", 0.0)
    check_num(p2, "elec_peak_kwh", 0.0)
    check_num(p2, "water_m3", 2.0)
    check_num(p2, "gas_m3", 1.0)
    check_num(p2, "heat_gj", 0.2)
    check_num(p2, "carbon_kg_total", 19.5)
    check_num(p3, "elec_peak_kwh", 20.0)
    check_num(p3, "elec_flat_kwh", 0.0)
    check_num(p3, "elec_valley_kwh", 14.0)
    check_num(p3, "elec_total_kwh", 34.0)
    check_num(p3, "water_m3", 3.0)
    check_num(p3, "gas_m3", 1.5)
    check_num(p3, "heat_gj", 0.2)
    check_num(p3, "carbon_kg_total", 30.75)
    check_num(p4, "carbon_kg_total", 30.75)
    check_num(p4, "rejected_jump", 1.0)
    check_num(p4, "rejected_clock", 0.0)
    check_num(p4, "rejected_bad", 0.0)
    check_num(p5, "carbon_kg_total", 30.75)
    check_num(p5, "rejected_jump", 1.0)
    check_num(p5, "rejected_clock", 5.0)
    check_num(p5, "rejected_bad", 0.0)
    print(f"carbon-metering-pack evidence: connections={sizes} "
          f"seqs={[p.get('seq') for p in payloads]} "
          f"carbon={[p.get('carbon_kg_total') for p in payloads]}")
    return ("carbon-metering-pack built, ran, 5 ticks asserted "
            "(broker down queueing -> connect refused, one-connection flush "
            "of seq 1..3, jump rejection, clock rollback across 5 channels; "
            "loopback fake broker, not a real broker)")


# --------------------------------------------------------------------------
# basestation-energy-pack: synthetic hybrid power -> 7-tick state assertions
# --------------------------------------------------------------------------

def run_basestation_energy_pack(root):
    input_names = (
        "GRID_AVAILABLE", "LOAD_KW", "PV_KW", "BATTERY_SOC_PCT",
        "FUEL_PCT", "GENSET_RUNNING", "NOW_S", "DATA_AGE_S",
    )
    input_handles = {name: 61 + i for i, name in enumerate(input_names)}
    output_names = (
        "app.basestation-energy-pack.mode",
        "app.basestation-energy-pack.backup_hours",
        "app.basestation-energy-pack.usable_kwh",
        "app.basestation-energy-pack.net_load_kw",
        "app.basestation-energy-pack.battery_power_kw",
        "app.basestation-energy-pack.grid_import_kw",
        "app.basestation-energy-pack.genset_cmd",
        "app.basestation-energy-pack.alarm",
        "app.basestation-energy-pack.valid",
    )
    output_handles = {name: 71 + i for i, name in enumerate(output_names)}
    base = 1728000000.0  # multiple of 86400 -> hour-of-day = 0

    # Synthetic ticks on the default config (capacity 100, reserve 20,
    # start 30, stop 80, min_run 1800, min_off 300, max_charge 3,
    # max_discharge 4, valley target 80, peak 18..22, valley 0..6,
    # warn 6, critical 2, max_age 60, fuel warn 20).
    # publish tuple follows output_names order.
    ticks = [
        # 12:00 flat, grid present: usable=(60-20)=40, net=5-1=4,
        # backup=10, battery 0, grid 4 -> mode grid, hold, ok.
        dict(now=base + 12 * 3600, grid=1.0, load=5.0, pv=1.0, soc=60.0,
             fuel=80.0, genset=0.0, age=1.0, quality="good",
             publish=(1.0, 10.0, 40.0, 4.0, 0.0, 4.0, 0.0, 0.0, 1.0),
             mode="grid", cmd="hold", alarm="ok"),
        # 18:00 peak: net=5, discharge=min(5,4)=4, grid 1 -> grid/hold/ok.
        dict(now=base + 18 * 3600, grid=1.0, load=6.0, pv=1.0, soc=70.0,
             fuel=80.0, genset=0.0, age=1.0, quality="good",
             publish=(1.0, 10.0, 50.0, 5.0, 4.0, 1.0, 0.0, 0.0, 1.0),
             mode="grid", cmd="hold", alarm="ok"),
        # Next day 02:00 valley: net=3, charge=3, grid=6; backup=20/3.
        dict(now=base + 86400 + 2 * 3600, grid=1.0, load=3.0, pv=0.0,
             soc=40.0, fuel=80.0, genset=0.0, age=1.0, quality="good",
             publish=(1.0, 20.0 / 3.0, 20.0, 3.0, -3.0, 6.0, 0.0, 0.0, 1.0),
             mode="grid", cmd="hold", alarm="ok"),
        # Bad quality on BATTERY_SOC_PCT -> fail-closed: mode invalid,
        # backup -1 sentinel, genset hold, alarm data_invalid, valid 0.
        dict(now=base + 86400 + 2 * 3600 + 60, grid=0.0, load=5.0, pv=0.0,
             soc=25.0, fuel=80.0, genset=0.0, age=1.0,
             quality="bad:BATTERY_SOC_PCT",
             publish=(0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0),
             mode="invalid", cmd="hold", alarm="data_invalid"),
        # Grid absent, stopped long enough, soc 25 <= start 30 -> START;
        # usable=5, net=10, backup=0.5 < critical 2 -> critical; battery
        # discharge min(10,4)=4.
        dict(now=base + 86400 + 5 * 3600, grid=0.0, load=10.0, pv=0.0,
             soc=25.0, fuel=80.0, genset=0.0, age=1.0, quality="good",
             publish=(2.0, 0.5, 5.0, 10.0, 4.0, 0.0, 1.0, 2.0, 1.0),
             mode="battery", cmd="start", alarm="critical"),
        # Genset feedback turns running: timer starts now -> run_elapsed 0,
        # so soc 85 >= stop 80 still HOLD; usable=65, net=4, backup=16.25.
        dict(now=base + 86400 + 5 * 3600 + 60, grid=0.0, load=4.0, pv=0.0,
             soc=85.0, fuel=80.0, genset=1.0, age=1.0, quality="good",
             publish=(3.0, 16.25, 65.0, 4.0, 0.0, 0.0, 0.0, 0.0, 1.0),
             mode="genset", cmd="hold", alarm="ok"),
        # After 1800 s >= min_run -> STOP.
        dict(now=base + 86400 + 5 * 3600 + 60 + 1800, grid=0.0, load=4.0,
             pv=0.0, soc=85.0, fuel=80.0, genset=1.0, age=1.0,
             quality="good",
             publish=(3.0, 16.25, 65.0, 4.0, 0.0, 0.0, 2.0, 0.0, 1.0),
             mode="genset", cmd="stop", alarm="ok"),
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            host.send({"id": 9200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"basestation resolve input mismatch: {args!r}")
                for name in output_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": output_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"basestation resolve output mismatch: {args!r}")
            readings = {
                "GRID_AVAILABLE": tick["grid"],
                "LOAD_KW": tick["load"],
                "PV_KW": tick["pv"],
                "BATTERY_SOC_PCT": tick["soc"],
                "FUEL_PCT": tick["fuel"],
                "GENSET_RUNNING": tick["genset"],
                "NOW_S": tick["now"],
                "DATA_AGE_S": tick["age"],
            }
            for name in input_names:
                point_quality = "good"
                if tick["quality"].startswith("bad:"):
                    if tick["quality"].split(":", 1)[1] == name:
                        point_quality = "bad"
                args = host.expect_call("point_read", {
                    "value": {"float": readings[name]},
                    "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"tick {index + 1} read handle mismatch: {args!r}")
            for name, want in zip(output_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                value = (sample.get("value") or {}).get("float")
                if args.get("handle") != output_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(value, (int, float)) or \
                        abs(value - want) > 1e-6:
                    raise HarnessError(
                        f"tick {index + 1} publish {name} mismatch: "
                        f"{args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("basestation-energy-pack ") or \
                    f"mode={tick['mode']}" not in msg or \
                    f"genset_cmd={tick['cmd']}" not in msg or \
                    f"alarm={tick['alarm']}" not in msg:
                raise HarnessError(
                    f"tick {index + 1} log mismatch: {args!r}")
            ack = host.recv()
            if ack.get("id") != 9200 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"tick {index + 1} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "basestation-energy-pack",
            ["catalog/seeds/basestation-energy-pack/"
             "basestation_energy_app.c",
             "catalog/seeds/basestation-energy-pack/basestation_energy.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/basestation-energy-pack",
             LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("basestation-energy-pack built, ran, 7 ticks asserted "
            "(flat backup / peak shave / valley charge / bad-quality "
            "fail-closed / genset START with critical backup / running "
            "HOLD / STOP after min_run)")


# --------------------------------------------------------------------------
# water-utility-pack seed: constant-pressure pumps / leak rate / quality
# --------------------------------------------------------------------------

def run_water_utility_pack(root):
    input_names = (
        "FLOW_M3H", "PRESSURE_KPA", "LEVEL_M", "TURBIDITY_NTU",
        "RESIDUAL_CL_MG_L", "PH",
        "PUMP1_RUNNING", "PUMP2_RUNNING", "PUMP3_RUNNING", "PUMP4_RUNNING",
        "PUMP1_RUNTIME_H", "PUMP2_RUNTIME_H", "PUMP3_RUNTIME_H",
        "PUMP4_RUNTIME_H",
        "SUPPLY_M3", "BILLED_M3", "DATA_AGE_S",
    )
    input_handles = {name: 11 + i for i, name in enumerate(input_names)}
    publish_names = (
        "app.water-utility-pack.pump_1_cmd",
        "app.water-utility-pack.pump_2_cmd",
        "app.water-utility-pack.pump_3_cmd",
        "app.water-utility-pack.pump_4_cmd",
        "app.water-utility-pack.target_pumps",
        "app.water-utility-pack.dry_run",
        "app.water-utility-pack.leak_rate_pct",
        "app.water-utility-pack.leak_valid",
        "app.water-utility-pack.alarm_mask",
        "app.water-utility-pack.flags",
    )
    publish_handles = {name: 31 + i for i, name in enumerate(publish_names)}
    base_values = {
        "FLOW_M3H": 120.0,
        "PRESSURE_KPA": 350.0,
        "LEVEL_M": 2.5,
        "TURBIDITY_NTU": 0.5,
        "RESIDUAL_CL_MG_L": 1.0,
        "PH": 7.2,
        "PUMP1_RUNNING": 1.0,
        "PUMP2_RUNNING": 0.0,
        "PUMP3_RUNNING": 0.0,
        "PUMP4_RUNNING": 1.0,
        "PUMP1_RUNTIME_H": 500.0,
        "PUMP2_RUNTIME_H": 80.0,
        "PUMP3_RUNTIME_H": 12.0,
        "PUMP4_RUNTIME_H": 200.0,
        "SUPPLY_M3": 10000.0,
        "BILLED_M3": 8500.0,
        "DATA_AGE_S": 5.0,
    }
    # Independent hand-computed expectations from the water-utility-pack spec
    # (default config: setpoint 350 kPa, deadband 20 => band [330, 370]):
    # tick1: pressure 300 < 330; running pumps 1(500h) & 4(200h); stopped
    #        pumps 2(80h) & 3(12h) -> shortest = pump3 (index 2) START;
    #        target 2+1=3; leak=(10000-8500)/10000*100=15.0%; no alarms.
    # tick2: pressure 400 > 370; running pumps 1(100h),2(900h),4(400h) ->
    #        longest = pump2 (index 1) STOP; target 3-1=2;
    #        turbidity 1.5 > 1.0 -> alarm bit 0x01;
    #        leak=(5000-4500)/5000*100=10.0%.
    # tick3: PRESSURE_KPA host quality bad -> stale fail-closed: all STOP,
    #        target 0, leak -1 sentinel invalid, alarms 0, flags stale|leak_invalid
    #        = 0x02|0x10 = 0x12 (18).
    ticks = [
        {"overrides": {"PRESSURE_KPA": 300.0},
         "bad_tag": None,
         "publish": [0.0, 0.0, 1.0, 0.0, 3.0, 0.0, 15.0, 1.0, 0.0, 0.0],
         "reason": "start_pump"},
        {"overrides": {"PRESSURE_KPA": 400.0, "TURBIDITY_NTU": 1.5,
                       "PUMP1_RUNNING": 1.0, "PUMP2_RUNNING": 1.0,
                       "PUMP3_RUNNING": 0.0, "PUMP4_RUNNING": 1.0,
                       "PUMP1_RUNTIME_H": 100.0, "PUMP2_RUNTIME_H": 900.0,
                       "PUMP3_RUNTIME_H": 20.0, "PUMP4_RUNTIME_H": 400.0,
                       "SUPPLY_M3": 5000.0, "BILLED_M3": 4500.0},
         "bad_tag": None,
         "publish": [0.0, 2.0, 0.0, 0.0, 2.0, 0.0, 10.0, 1.0, 1.0, 0.0],
         "reason": "stop_pump"},
        {"overrides": {},
         "bad_tag": "PRESSURE_KPA",
         "publish": [2.0, 2.0, 2.0, 2.0, 0.0, 0.0, -1.0, 0.0, 0.0, 18.0],
         "reason": "stale"},
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            values = dict(base_values)
            values.update(tick["overrides"])
            host.send({"id": 9200 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"water-utility-pack input resolve mismatch: "
                            f"{args!r}")
                for name in publish_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": publish_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"water-utility-pack publish resolve mismatch: "
                            f"{args!r}")
            for name in input_names:
                quality = "bad" if name == tick["bad_tag"] else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": values[name]},
                    "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"water-utility-pack read handle mismatch: {args!r}")
            for name, want in zip(publish_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                got = (sample.get("value") or {}).get("float")
                if args.get("handle") != publish_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(got, (int, float)) or \
                        abs(got - want) > 1e-6:
                    raise HarnessError(
                        f"water-utility-pack tick {index + 1} publish "
                        f"{name} mismatch: {args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("water-utility-pack "):
                raise HarnessError(
                    f"water-utility-pack tick {index + 1} log mismatch: "
                    f"{args!r}")
            fields = {}
            for token in msg.split():
                if "=" in token:
                    key, value = token.split("=", 1)
                    fields[key] = value
            for key in ("reason", "target", "dry_run", "leak_rate_pct",
                        "leak_valid", "alarm_mask", "flags"):
                if key not in fields:
                    raise HarnessError(
                        f"water-utility-pack tick {index + 1} log missing "
                        f"{key}: {msg!r}")
            want = tick["publish"]
            if fields["reason"] != tick["reason"] or \
                    fields["target"] != str(int(want[4])) or \
                    fields["dry_run"] != str(int(want[5])) or \
                    fields["leak_valid"] != str(int(want[7])) or \
                    fields["alarm_mask"] != str(int(want[8])) or \
                    fields["flags"] != str(int(want[9])) or \
                    abs(float(fields["leak_rate_pct"]) - want[6]) > 1e-4:
                raise HarnessError(
                    f"water-utility-pack tick {index + 1} log fields "
                    f"mismatch: {msg!r}")
            ack = host.recv()
            if ack.get("id") != 9200 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"water-utility-pack tick {index + 1} ack mismatch: "
                    f"{ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "water-utility-pack",
            ["catalog/seeds/water-utility-pack/water_utility_app.c",
             "catalog/seeds/water-utility-pack/water_utility.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/water-utility-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("water-utility-pack built, ran, 3 ticks asserted "
            "(start shortest-runtime pump3, stop longest-runtime pump2 with "
            "turbidity alarm and 10% leak, bad-quality fail-closed stale; "
            "fake host, not real pumps/VFD)")


# --------------------------------------------------------------------------
# marine-pack seed: vessel hybrid power six-tick assertion with carried state
# --------------------------------------------------------------------------

def run_marine_pack(root):
    input_names = (
        "GENSET_KW", "SHORE_CONNECTED", "SHORE_KW", "LOAD_KW",
        "BATTERY_SOC_PCT", "FUEL_FLOW_LPH", "SPEED_KN", "DT_S",
        "VOYAGE_RESET", "DATA_AGE_S",
    )
    input_handles = {name: 91 + i for i, name in enumerate(input_names)}
    output_names = (
        "app.marine-pack.mode",
        "app.marine-pack.genset_load_pct",
        "app.marine-pack.battery_power_kw",
        "app.marine-pack.shore_import_kw",
        "app.marine-pack.load_shed_tier",
        "app.marine-pack.voyage_fuel_l",
        "app.marine-pack.voyage_energy_kwh",
        "app.marine-pack.voyage_distance_nm",
        "app.marine-pack.fuel_per_nm",
        "app.marine-pack.sfc_g_per_kwh",
        "app.marine-pack.alarm",
        "app.marine-pack.valid",
    )
    output_handles = {name: 111 + i for i, name in enumerate(output_names)}

    # Independent hand-computed expectations from the marine-pack spec
    # (default config: rated 1000 kW, shore 500 kW, reserve 30%,
    # charge target 80%, max charge 100 kW, max discharge 150 kW,
    # assist 85%, shed 95%, density 0.85 kg/L, max_age 60 s, max_dt 3600 s).
    # publish tuple follows output_names order:
    # (mode, load_pct, battery_kw, shore_import_kw, tier, fuel_l, energy_kwh,
    #  distance_nm, fuel_per_nm, sfc_g_per_kwh, alarm, valid).
    # Values in input_names order:
    # (genset, connected, shore, load, soc, flow, speed, dt, reset, age).
    ticks = [
        # tick1 shore charging: load 300 <= 500, soc 50 < 80 ->
        # battery = -min(100, 500-300) = -100; fuel 0, load energy 300,
        # genset energy 0, distance 0 -> fpn -1, sfc -1; tier 0, alarm ok.
        dict(inputs=(0.0, 1.0, 300.0, 300.0, 50.0, 0.0, 0.0, 3600.0,
                     1.0, 0.0), bad=None,
             publish=(1.0, 0.0, -100.0, 300.0, 0.0, 0.0, 300.0, 0.0,
                      -1.0, -1.0, 0.0, 1.0),
             mode="shore", alarm="ok", valid=1),
        # tick2 genset normal (carried state): load_pct 60 <= 85 ->
        # genset; charge min(100, 850-600) = 100 -> -100; fuel 150,
        # load energy 300+800=1100, genset energy 600, distance 10 ->
        # fpn 15, sfc 150*0.85*1000/600 = 212.5; tier 0, alarm ok.
        dict(inputs=(600.0, 0.0, 0.0, 800.0, 50.0, 150.0, 10.0, 3600.0,
                     0.0, 0.0), bad=None,
             publish=(2.0, 60.0, -100.0, 0.0, 0.0, 150.0, 1100.0, 10.0,
                      15.0, 212.5, 0.0, 1.0),
             mode="genset", alarm="ok", valid=1),
        # tick3 hybrid assist: load_pct 92 > 85 -> hybrid_assist; soc 60 >
        # 30 -> discharge min(150, 920-850) = 70; dt 0.5 h adds fuel 115,
        # load energy 460, genset energy 460, distance 6. Cumulative:
        # fuel 265, load 1560, genset 1060, distance 16 -> fpn 265/16 =
        # 16.5625, sfc 265*0.85*1000/1060 = 212.5; tier 1 (85<92<95),
        # alarm warn.
        dict(inputs=(920.0, 0.0, 0.0, 920.0, 60.0, 230.0, 12.0, 1800.0,
                     0.0, 0.0), bad=None,
             publish=(3.0, 92.0, 70.0, 0.0, 1.0, 265.0, 1560.0, 16.0,
                      16.5625, 212.5, 1.0, 1.0),
             mode="hybrid_assist", alarm="warn", valid=1),
        # tick4 overload: load_pct 98 > 85 -> hybrid_assist; soc 25 <= 30
        # -> battery 0; tier 98 >= 95 -> 2, alarm critical. Adds fuel 245,
        # load 980, genset 980, distance 0. Cumulative fuel 510, load 2540,
        # genset 2040, distance 16 -> fpn 51/1.6 = 31.875, sfc 212.5.
        dict(inputs=(980.0, 0.0, 0.0, 980.0, 25.0, 245.0, 0.0, 3600.0,
                     0.0, 0.0), bad=None,
             publish=(3.0, 98.0, 0.0, 0.0, 2.0, 510.0, 2540.0, 16.0,
                      31.875, 212.5, 2.0, 1.0),
             mode="hybrid_assist", alarm="critical", valid=1),
        # tick5 bad quality on LOAD_KW -> fail-closed: mode invalid,
        # alarm data_invalid, tier 0, numeric advisory outputs 0, voyage
        # accumulators output existing state (510/2540/16) and do not
        # advance; fpn/sfc -1 sentinel.
        dict(inputs=(600.0, 0.0, 0.0, 800.0, 50.0, 150.0, 10.0, 3600.0,
                     0.0, 0.0), bad="LOAD_KW",
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 510.0, 2540.0, 16.0,
                      -1.0, -1.0, 3.0, 0.0),
             mode="invalid", alarm="data_invalid", valid=0),
        # tick6 reset then single tick battery_only: reset clears all four
        # accumulators, then load 100*1 h = 100 kWh, distance 5*1 = 5 nm,
        # fuel 0 -> fpn 0/5 = 0, genset energy 0 -> sfc -1. soc 90 > 30 ->
        # battery min(150, 100) = +100; tier 0; battery_only -> alarm warn.
        dict(inputs=(0.0, 0.0, 0.0, 100.0, 90.0, 0.0, 5.0, 3600.0,
                     1.0, 0.0), bad=None,
             publish=(4.0, 0.0, 100.0, 0.0, 0.0, 0.0, 100.0, 5.0,
                      0.0, -1.0, 1.0, 1.0),
             mode="battery_only", alarm="warn", valid=1),
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            host.send({"id": 9300 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"marine-pack resolve input mismatch: {args!r}")
                for name in output_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": output_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"marine-pack resolve output mismatch: {args!r}")
            for name, value in zip(input_names, tick["inputs"]):
                point_quality = "bad" if name == tick["bad"] else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": value},
                    "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"marine-pack tick {index + 1} read handle "
                        f"mismatch: {args!r}")
            for name, want in zip(output_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                value = (sample.get("value") or {}).get("float")
                if args.get("handle") != output_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(value, (int, float)) or \
                        abs(value - want) > 1e-6:
                    raise HarnessError(
                        f"marine-pack tick {index + 1} publish {name} "
                        f"mismatch: {args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("marine-pack ") or \
                    f"mode={tick['mode']}" not in msg or \
                    f"alarm={tick['alarm']}" not in msg or \
                    f"valid={tick['valid']}" not in msg:
                raise HarnessError(
                    f"marine-pack tick {index + 1} log mismatch: {args!r}")
            ack = host.recv()
            if ack.get("id") != 9300 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"marine-pack tick {index + 1} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "marine-pack",
            ["catalog/seeds/marine-pack/marine_app.c",
             "catalog/seeds/marine-pack/marine.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/marine-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("marine-pack built, ran, 6 ticks asserted "
            "(shore charge / genset normal / hybrid assist / overload "
            "critical / bad-quality fail-closed with preserved voyage "
            "totals / reset then battery-only single tick; synthetic "
            "inputs, not real marine hardware)")


# --------------------------------------------------------------------------
# datacenter-pack seed: dual feeds/UPS/PDU monitoring, PUE, alarms, runtime
# --------------------------------------------------------------------------

def run_datacenter_pack(root):
    input_names = (
        "DC_FEED_A_W", "DC_FEED_B_W", "DC_UPS_INPUT_W",
        "DC_UPS_OUTPUT_W", "DC_IT_LOAD_W",
        "DC_BRANCH1_IA_A", "DC_BRANCH1_IB_A", "DC_BRANCH1_IC_A",
        "DC_BRANCH2_IA_A", "DC_BRANCH2_IB_A", "DC_BRANCH2_IC_A",
        "DC_BRANCH3_IA_A", "DC_BRANCH3_IB_A", "DC_BRANCH3_IC_A",
        "DC_BRANCH4_IA_A", "DC_BRANCH4_IB_A", "DC_BRANCH4_IC_A",
    )
    input_handles = {name: 61 + i for i, name in enumerate(input_names)}
    publish_names = (
        "app.datacenter-pack.pue",
        "app.datacenter-pack.ups_runtime_min",
        "app.datacenter-pack.max_branch_load_permille",
        "app.datacenter-pack.max_unbalance_permille",
        "app.datacenter-pack.alarm_flags",
        "app.datacenter-pack.status_code",
    )
    publish_handles = {name: 81 + i for i, name in enumerate(publish_names)}
    base_values = {
        "DC_FEED_A_W": 2400.0,
        "DC_FEED_B_W": 600.0,
        "DC_UPS_INPUT_W": 3000.0,
        "DC_UPS_OUTPUT_W": 2000.0,
        "DC_IT_LOAD_W": 2000.0,
        "DC_BRANCH1_IA_A": 20.0, "DC_BRANCH1_IB_A": 20.0,
        "DC_BRANCH1_IC_A": 20.0,
        "DC_BRANCH2_IA_A": 10.0, "DC_BRANCH2_IB_A": 10.0,
        "DC_BRANCH2_IC_A": 10.0,
        "DC_BRANCH3_IA_A": 5.0, "DC_BRANCH3_IB_A": 5.0,
        "DC_BRANCH3_IC_A": 5.0,
        "DC_BRANCH4_IA_A": 0.0, "DC_BRANCH4_IB_A": 0.0,
        "DC_BRANCH4_IC_A": 0.0,
    }
    # Independent hand-computed expectations from the datacenter-pack spec:
    # tick0: PUE = (2400+600)/2000 = 1.5; runtime floor(1000*0.8*0.9*0.95*
    #        60/2000) = floor(20.52) = 20; b0 20/32*1000 = 625 max load;
    #        balanced branches -> unbalance 0; alarms 0.
    # tick1: PUE = (3600+1200)/2000 = 2.4 > 1.5 (bit 0x08);
    #        runtime floor(41040/2400) = 17; b0 30/30/35 on 32 A ->
    #        35/32*1000 = 1093.75 -> 1094 > 1000 (overload 0x01);
    #        b2 20/10/20 sum 50, dev max(|60-50|,|30-50|,|60-50|) = 20 ->
    #        20*1000/50 = 400 > 200 (unbalance 0x02); alarms 0x0b = 11.
    # tick2: UPS 4800 W -> floor(41040/4800) = floor(8.55) = 8 < 10
    #        (low runtime 0x04); feeds 3000/IT 2000 -> PUE 1.5 boundary
    #        (strict > means no PUE alarm); clean branches.
    # tick3: point_read error -> fail-closed status 1, other five 0.
    # tick4: bad quality branch current -> fail-closed status 1, others 0.
    ticks = [
        {"wants": [1.5, 20.0, 625.0, 0.0, 0.0, 0.0], "reason": "ok"},
        {"overrides": {
            "DC_FEED_A_W": 3600.0, "DC_FEED_B_W": 1200.0,
            "DC_UPS_INPUT_W": 3600.0, "DC_UPS_OUTPUT_W": 2400.0,
            "DC_BRANCH1_IA_A": 30.0, "DC_BRANCH1_IB_A": 30.0,
            "DC_BRANCH1_IC_A": 35.0,
            "DC_BRANCH2_IA_A": 20.0, "DC_BRANCH2_IB_A": 10.0,
            "DC_BRANCH2_IC_A": 20.0,
            "DC_BRANCH3_IA_A": 8.0, "DC_BRANCH3_IB_A": 8.0,
            "DC_BRANCH3_IC_A": 8.0,
        }, "wants": [2.4, 17.0, 1094.0, 400.0, 11.0, 0.0], "reason": "ok"},
        {"overrides": {"DC_UPS_INPUT_W": 4800.0, "DC_UPS_OUTPUT_W": 4800.0},
         "wants": [1.5, 8.0, 625.0, 0.0, 4.0, 0.0], "reason": "ok"},
        {"read_fail": "DC_UPS_OUTPUT_W",
         "wants": [0.0, 0.0, 0.0, 0.0, 0.0, 1.0], "reason": "invalid"},
        {"bad_quality": "DC_BRANCH2_IC_A",
         "wants": [0.0, 0.0, 0.0, 0.0, 0.0, 1.0], "reason": "invalid"},
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            values = dict(base_values)
            values.update(tick.get("overrides", {}))
            host.send({"id": 9300 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"datacenter-pack resolve input mismatch: {args!r}")
                for name in publish_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": publish_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"datacenter-pack resolve publish mismatch: "
                            f"{args!r}")
            for name in input_names:
                if name == tick.get("read_fail"):
                    args = host.expect_call("point_read", code="internal")
                    if args.get("handle") != input_handles[name]:
                        raise HarnessError(
                            f"datacenter-pack read-fail handle mismatch: "
                            f"{args!r}")
                    continue
                quality = "bad" if name == tick.get("bad_quality") else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": values[name]},
                    "quality": quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"datacenter-pack read handle mismatch: {args!r}")
            for name, want in zip(publish_names, tick["wants"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                got = (sample.get("value") or {}).get("float")
                if args.get("handle") != publish_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(got, (int, float)) or \
                        abs(got - want) > 1e-6:
                    raise HarnessError(
                        f"datacenter-pack tick {index} publish {name} "
                        f"mismatch: {args!r} (want {want})")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("datacenter-pack "):
                raise HarnessError(
                    f"datacenter-pack tick {index} log mismatch: {args!r}")
            if f"reason={tick['reason']}" not in msg:
                raise HarnessError(
                    f"datacenter-pack tick {index} reason mismatch: {msg!r}")
            if tick["reason"] == "ok":
                fields = {}
                for token in msg.split():
                    if "=" in token:
                        key, value = token.split("=", 1)
                        fields[key] = value
                if abs(float(fields.get("pue", "nan")) -
                       tick["wants"][0]) > 1e-4 or \
                        int(fields.get("runtime_min", "-1")) != \
                        int(tick["wants"][1]) or \
                        int(fields.get("max_branch_permille", "-1")) != \
                        int(tick["wants"][2]) or \
                        int(fields.get("max_unbalance_permille", "-1")) != \
                        int(tick["wants"][3]) or \
                        fields.get("alarms") != \
                        f"0x{int(tick['wants'][4]):x}":
                    raise HarnessError(
                        f"datacenter-pack tick {index} log fields mismatch: "
                        f"{msg!r}")
            elif "status=1" not in msg:
                raise HarnessError(
                    f"datacenter-pack tick {index} invalid log mismatch: "
                    f"{msg!r}")
            ack = host.recv()
            if ack.get("id") != 9300 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"datacenter-pack tick {index} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "datacenter-pack",
            ["catalog/seeds/datacenter-pack/datacenter_pack_app.c",
             "catalog/seeds/datacenter-pack/datacenter_pack.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/datacenter-pack", LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("datacenter-pack built, ran, 5 ticks asserted "
            "(PUE 1.5/2.4, runtime 20/17/8 min, branch load 1094 and "
            "unbalance 400 alarms, read-fail and bad-quality fail-closed; "
            "fake host, not real hardware)")

# --------------------------------------------------------------------------
# mfg-oee-vibration-pack seed: manufacturing OEE + vibration maintenance
# twelve-tick assertion with carried ring/window and alarm state
# --------------------------------------------------------------------------

def run_mfg_oee_vibration_pack(root):
    input_names = (
        "PLANNED_TIME_S", "RUN_TIME_S", "IDEAL_CYCLE_S", "TOTAL_COUNT",
        "GOOD_COUNT", "VIB_SAMPLE", "DATA_AGE_S",
    )
    input_handles = {name: 101 + i for i, name in enumerate(input_names)}
    output_names = (
        "app.mfg-oee-vibration-pack.availability",
        "app.mfg-oee-vibration-pack.performance",
        "app.mfg-oee-vibration-pack.quality",
        "app.mfg-oee-vibration-pack.oee",
        "app.mfg-oee-vibration-pack.vib_rms",
        "app.mfg-oee-vibration-pack.vib_kurtosis",
        "app.mfg-oee-vibration-pack.vib_crest_factor",
        "app.mfg-oee-vibration-pack.maint_alarm",
        "app.mfg-oee-vibration-pack.valid",
    )
    output_handles = {name: 111 + i for i, name in enumerate(output_names)}

    # Independent hand-computed expectations from the pack spec.
    # Default config: high RMS 5, low 1, band 1 (release 2), confirm 2,
    # window size 4, max |sample| 1000, max age 60 s.
    # publish tuple order:
    # (availability, performance, quality, oee, vib_rms, vib_kurtosis,
    #  vib_crest_factor, maint_alarm, valid)
    # input tuple order:
    # (planned_time_s, run_time_s, ideal_cycle_s, total_count, good_count,
    #  vib_sample, data_age_s)
    inv = (-1.0, -1.0, -1.0, -1.0, -1.0, -1.0, -1.0, 2.0, 0.0)
    # OEE normal: 3000/3600=5/6, 0.8*3000/3000=0.8, 2970/3000=0.99,
    # 5/6*0.8*0.99 = 0.66.
    oee_normal = (5.0 / 6.0, 0.8, 0.99, 0.66)
    # OEE performance clamp: 6600/7200=11/12, raw 0.8*9000/6600=12/11
    # -> clamped 1.0, 8910/9000=0.99, oee = 11/12*0.99 = 0.9075.
    oee_clamp = (11.0 / 12.0, 1.0, 0.99, 0.9075)
    # Window features (window 4):
    #  {1,-1,1,-1}: rms 1, excess kurtosis -2, crest 1.
    #  {-1,1,-1,8}: sumsq 67 -> rms sqrt(67/4)=4.092676; mean 1.75,
    #    m2 13.6875, m4 410.14453125 -> kurt -0.81078376; crest 1.954711.
    #  {1,-1,8,8}: sumsq 130 -> rms sqrt(32.5)=5.700877; mean 4,
    #    m2 16.5, m4 304.5 -> kurt -1.88154270; crest 1.40329283.
    #  {-1,8,8,1}: same multiset -> same features.
    #  {8,8,1,1}: rms 5.700877; mean 4.5; deviations 3.5,3.5,-3.5,-3.5
    #    => m2 12.25, m4 150.0625 -> excess 150.0625/150.0625 - 3 = -2.0;
    #    crest 1.40329283.
    #  {8,1,1,1}: sumsq 67 -> rms 4.092676; mean 2.75; deviations
    #    5.25,-1.75,-1.75,-1.75 => m2 9.1875, m4 196.95703125 -> excess
    #    196.95703125/84.41015625 - 3 = -0.66666667; crest 1.954711.
    #  {1,1,1,1}: rms 1, variance 0 -> kurtosis sentinel -1, crest 1.
    rms_t5 = (67.0 / 4.0) ** 0.5
    rms_t6 = (130.0 / 4.0) ** 0.5
    ticks = [
        # t1-t3: fewer than 4 samples -> vib_warmup fail-closed; ring
        # fills with samples 1,-1,1; outputs are all -1 / data_invalid.
        dict(inputs=(3600.0, 3000.0, 0.8, 3000.0, 2970.0, 1.0, 0.0),
             bad=None, publish=inv, alarm="data_invalid",
             reason="vib_warmup", valid=0),
        dict(inputs=(3600.0, 3000.0, 0.8, 3000.0, 2970.0, -1.0, 0.0),
             bad=None, publish=inv, alarm="data_invalid",
             reason="vib_warmup", valid=0),
        dict(inputs=(3600.0, 3000.0, 0.8, 3000.0, 2970.0, 1.0, 0.0),
             bad=None, publish=inv, alarm="data_invalid",
             reason="vib_warmup", valid=0),
        # t4: window {1,-1,1,-1}, normal OEE 0.66, normal alarm.
        dict(inputs=(3600.0, 3000.0, 0.8, 3000.0, 2970.0, -1.0, 0.0),
             bad=None,
             publish=oee_normal + (1.0, -2.0, 1.0, 0.0, 1.0),
             alarm="normal", reason="ok", valid=1),
        # t5: performance clamp OEE 0.9075; window {-1,1,-1,8} rms 4.093
        # < 5 -> normal, enter count 0.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 8.0, 0.0),
             bad=None,
             publish=oee_clamp + (rms_t5, -0.8107837618064679,
                                  8.0 / rms_t5, 0.0, 1.0),
             alarm="normal", reason="ok", valid=1),
        # t6: window {1,-1,8,8} rms 5.701 >= 5 -> enter count 1 of 2,
        # still normal.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 8.0, 0.0),
             bad=None,
             publish=oee_clamp + (rms_t6, -1.881542699724518,
                                  8.0 / rms_t6, 0.0, 1.0),
             alarm="normal", reason="ok", valid=1),
        # t7: window {-1,8,8,1} rms 5.701 -> enter count 2 -> ALARM.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 1.0, 0.0),
             bad=None,
             publish=oee_clamp + (rms_t6, -1.881542699724518,
                                  8.0 / rms_t6, 1.0, 1.0),
             alarm="alarm", reason="ok", valid=1),
        # t8: window {8,8,1,1} rms 5.701 >= 5, alarm stays.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 1.0, 0.0),
             bad=None,
             publish=oee_clamp + (rms_t6, -2.0, 8.0 / rms_t6, 1.0, 1.0),
             alarm="alarm", reason="ok", valid=1),
        # t9: window {8,1,1,1} rms 4.093 in hysteresis band (2, 5):
        # > release 2, so alarm stays.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 1.0, 0.0),
             bad=None,
             publish=oee_clamp + (rms_t5, -0.6666666666666666,
                                  8.0 / rms_t5, 1.0, 1.0),
             alarm="alarm", reason="ok", valid=1),
        # t10: bad-quality VIB_SAMPLE read -> quality_good=false, fail
        # closed: all numeric -1, data_invalid; window/alarm preserved.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 1.0, 0.0),
             bad="VIB_SAMPLE", publish=inv, alarm="data_invalid",
             reason="quality_bad", valid=0),
        # t11: window {1,1,1,1} rms 1 <= release 2 -> exit count 1 of 2,
        # alarm still active; constant window kurtosis sentinel -1.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 1.0, 0.0),
             bad=None,
             publish=oee_clamp + (1.0, -1.0, 1.0, 1.0, 1.0),
             alarm="alarm", reason="ok", valid=1),
        # t12: exit count 2 -> alarm clears to normal.
        dict(inputs=(7200.0, 6600.0, 0.8, 9000.0, 8910.0, 1.0, 0.0),
             bad=None,
             publish=oee_clamp + (1.0, -1.0, 1.0, 0.0, 1.0),
             alarm="normal", reason="ok", valid=1),
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            host.send({"id": 9500 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"mfg-oee-vibration-pack resolve input mismatch: {args!r}")
                for name in output_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": output_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"mfg-oee-vibration-pack resolve output mismatch: {args!r}")
            for name, value in zip(input_names, tick["inputs"]):
                point_quality = "bad" if name == tick["bad"] else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": value},
                    "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"mfg-oee-vibration-pack tick {index + 1} read handle "
                        f"mismatch: {args!r}")
            for name, want in zip(output_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                value = (sample.get("value") or {}).get("float")
                if args.get("handle") != output_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(value, (int, float)) or \
                        abs(value - want) > 1e-6:
                    raise HarnessError(
                        f"mfg-oee-vibration-pack tick {index + 1} publish {name} "
                        f"mismatch: {args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("mfg-oee-vibration-pack ") or \
                    f"maint_alarm={tick['alarm']}" not in msg or \
                    f"reason={tick['reason']}" not in msg or \
                    f"valid={tick['valid']}" not in msg:
                raise HarnessError(
                    f"mfg-oee-vibration-pack tick {index + 1} log mismatch: {args!r}")
            ack = host.recv()
            if ack.get("id") != 9500 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"mfg-oee-vibration-pack tick {index + 1} ack mismatch: {ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "mfg-oee-vibration-pack",
            ["catalog/seeds/mfg-oee-vibration-pack/mfg_oee_vibration_app.c",
             "catalog/seeds/mfg-oee-vibration-pack/mfg_oee_vibration.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/mfg-oee-vibration-pack",
             LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("mfg-oee-vibration-pack built, ran, 12 ticks asserted "
            "(3-tick window warmup fail-closed / OEE 0.66 normal / "
            "performance clamp 0.9075 / vibration RMS alarm entry after "
            "2 windows / hysteresis band hold / bad-quality fail-closed "
            "with alarm preserved / 2-window alarm exit; synthetic "
            "OPC-UA point injection, codec not merged)")


# --------------------------------------------------------------------------
# hvac-coldchain-pack seed: cold-chain zone adjudication + AHU advisory
# state machine, ten-tick assertion with carried state
# --------------------------------------------------------------------------

def run_hvac_coldchain_pack(root):
    input_names = (
        "ZONE1_TEMP_C", "ZONE2_TEMP_C", "ZONE3_TEMP_C", "ZONE4_TEMP_C",
        "CO2_PPM", "RETURN_AIR_TEMP_C", "DT_S", "DATA_AGE_S",
    )
    input_handles = {name: 121 + i for i, name in enumerate(input_names)}
    output_names = (
        "app.hvac-coldchain-pack.zone1_state",
        "app.hvac-coldchain-pack.zone2_state",
        "app.hvac-coldchain-pack.zone3_state",
        "app.hvac-coldchain-pack.zone4_state",
        "app.hvac-coldchain-pack.zone_worst_idx",
        "app.hvac-coldchain-pack.zone_worst_state",
        "app.hvac-coldchain-pack.excursion_s",
        "app.hvac-coldchain-pack.sat_setpoint_c",
        "app.hvac-coldchain-pack.damper_pct",
        "app.hvac-coldchain-pack.ahu_mode",
        "app.hvac-coldchain-pack.alarm",
        "app.hvac-coldchain-pack.valid",
    )
    output_handles = {name: 131 + i for i, name in enumerate(output_names)}

    # Independent hand-computed expectations from the pack spec.
    # Default config: zones 1-2 chilled [2,8] degC (mid 5), zones 3-4 frozen
    # [-25,-18] degC (mid -21.5), hyst 0.5; SAT 12..18 degC span 3;
    # DCV CO2 600..1200 ppm -> damper 10..100 %; excursion alarm 300 s;
    # economy enter <=800 ppm & load<=0.5, exit >=1000 ppm or >=1.5;
    # SAFE recovery 2 valid ticks.
    # publish order:
    # (z1,z2,z3,z4, worst_idx, worst_state, excursion_s, sat, damper,
    #  ahu_mode, alarm, valid) with zone state 0=in_band/1=high/2=low,
    #  ahu_mode 0=normal/1=economy/2=alarm/3=safe,
    #  alarm 0=ok/1=excursion/2=data_invalid.
    # input order:
    # (z1,z2,z3,z4, co2, return_air, dt, data_age).
    mid = (5.0, 5.0, -21.5, -21.5)
    ticks = [
        # t1: all mid -> hottest_dev 0 -> SAT 18; CO2 900 -> damper
        # 10+90*(300/600)=55; CO2 900 > 800 so economy stays false ->
        # normal; all in band, deviation tie -> worst idx 0, excursion 0.
        dict(inputs=mid + (900.0, 5.0, 100.0, 0.0), bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 18.0, 55.0,
                      0.0, 0.0, 1.0),
             mode="normal", alarm="ok", reason="ok", valid=1),
        # t2: CO2 600 <= 800 with load_dev 0 <= 0.5 -> ECONOMY;
        # damper endpoint 10; SAT 18.
        dict(inputs=mid + (600.0, 5.0, 100.0, 0.0), bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 18.0, 10.0,
                      1.0, 0.0, 1.0),
             mode="economy", alarm="ok", reason="ok", valid=1),
        # t3: CO2 1500 >= exit 1000 -> economy exits; >= 1200 -> damper
        # endpoint 100; normal.
        dict(inputs=mid + (1500.0, 5.0, 100.0, 0.0), bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 18.0, 100.0,
                      0.0, 0.0, 1.0),
             mode="normal", alarm="ok", reason="ok", valid=1),
        # t4: zone1 9.0 > high 8 -> HIGH; dt 100 -> excursion 100,
        # continuous 100 < 300. hottest_dev 9-5=4 -> SAT clamped 12;
        # CO2 900 -> damper 55; normal.
        dict(inputs=(9.0, 5.0, -21.5, -21.5, 900.0, 9.0, 100.0, 0.0),
             bad=None,
             publish=(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 100.0, 12.0, 55.0,
                      0.0, 0.0, 1.0),
             mode="normal", alarm="ok", reason="ok", valid=1),
        # t5: zone1 stays HIGH -> excursion 200, continuous 200 < 300.
        dict(inputs=(9.0, 5.0, -21.5, -21.5, 900.0, 9.0, 100.0, 0.0),
             bad=None,
             publish=(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 200.0, 12.0, 55.0,
                      0.0, 0.0, 1.0),
             mode="normal", alarm="ok", reason="ok", valid=1),
        # t6: continuous reaches 300 >= alarm 300 -> ALARM; excursion 300.
        dict(inputs=(9.0, 5.0, -21.5, -21.5, 900.0, 9.0, 100.0, 0.0),
             bad=None,
             publish=(1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 300.0, 12.0, 55.0,
                      2.0, 1.0, 1.0),
             mode="alarm", alarm="excursion", reason="ok", valid=1),
        # t7: zone1 6.0 < high - hyst 7.5 (and >= low 2) -> IN_BAND;
        # continuous resets, cumulative kept 300; all in band -> alarm
        # clears -> normal. hottest_dev 6-5=1 -> SAT 18-6*(1/3)=16;
        # CO2 900 -> damper 55; worst idx 0 in_band excursion 300.
        dict(inputs=(6.0, 5.0, -21.5, -21.5, 900.0, 6.0, 100.0, 0.0),
             bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 300.0, 16.0, 55.0,
                      0.0, 0.0, 1.0),
             mode="normal", alarm="ok", reason="ok", valid=1),
        # t8: ZONE1_TEMP_C quality bad -> quality_good false -> SAFE:
        # preserved zone states in_band, worst idx 0 (max excursion 300),
        # excursion 300, SAT midpoint (12+18)/2=15, damper min 10,
        # valid 0, alarm data_invalid.
        dict(inputs=mid + (900.0, 5.0, 100.0, 0.0), bad="ZONE1_TEMP_C",
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 300.0, 15.0, 10.0,
                      3.0, 2.0, 0.0),
             mode="safe", alarm="data_invalid", reason="quality_bad",
             valid=0),
        # t9: valid data, recovery tick 1 of 2 -> stays SAFE, state not
        # advanced (excursion still 300, not 400), reason safe_recovering.
        dict(inputs=mid + (900.0, 5.0, 100.0, 0.0), bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 300.0, 15.0, 10.0,
                      3.0, 2.0, 0.0),
             mode="safe", alarm="data_invalid", reason="safe_recovering",
             valid=0),
        # t10: valid data, recovery tick 2 of 2 -> exits SAFE and runs a
        # normal evaluation: zone1 6.0 in band, SAT 16, damper 55,
        # excursion stays 300, worst idx 0 in_band, normal, valid 1.
        dict(inputs=(6.0, 5.0, -21.5, -21.5, 900.0, 6.0, 100.0, 0.0),
             bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 300.0, 16.0, 55.0,
                      0.0, 0.0, 1.0),
             mode="normal", alarm="ok", reason="ok", valid=1),
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            host.send({"id": 9700 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"hvac-coldchain-pack resolve input mismatch: "
                            f"{args!r}")
                for name in output_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": output_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"hvac-coldchain-pack resolve output mismatch: "
                            f"{args!r}")
            for name, value in zip(input_names, tick["inputs"]):
                point_quality = "bad" if name == tick["bad"] else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": value},
                    "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"hvac-coldchain-pack tick {index + 1} read handle "
                        f"mismatch: {args!r}")
            for name, want in zip(output_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                value = (sample.get("value") or {}).get("float")
                if args.get("handle") != output_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(value, (int, float)) or \
                        abs(value - want) > 1e-6:
                    raise HarnessError(
                        f"hvac-coldchain-pack tick {index + 1} publish "
                        f"{name} mismatch: {args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("hvac-coldchain-pack ") or \
                    f"ahu_mode={tick['mode']}" not in msg or \
                    f"alarm={tick['alarm']}" not in msg or \
                    f"reason={tick['reason']}" not in msg or \
                    f"valid={tick['valid']}" not in msg:
                raise HarnessError(
                    f"hvac-coldchain-pack tick {index + 1} log mismatch: "
                    f"{args!r}")
            ack = host.recv()
            if ack.get("id") != 9700 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"hvac-coldchain-pack tick {index + 1} ack mismatch: "
                    f"{ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "hvac-coldchain-pack",
            ["catalog/seeds/hvac-coldchain-pack/hvac_coldchain_app.c",
             "catalog/seeds/hvac-coldchain-pack/hvac_coldchain.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/hvac-coldchain-pack",
             LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("hvac-coldchain-pack built, ran, 10 ticks asserted "
            "(in-band normal SAT max / economy DCV min / high CO2 damper "
            "max & economy exit / zone high excursion timing to alarm / "
            "hysteresis return keeps cumulative / bad-quality SAFE hold / "
            "recovery tick / 2-tick recovery exit to normal; synthetic "
            "BACnet point injection, codec not merged)")


# --------------------------------------------------------------------------
# marine-powertrain-pack seed: vessel propulsion engine J1939 condition
# monitoring, hysteresis grading + weak-link ring backlog + black-box events,
# ten-tick assertion with carried state
# --------------------------------------------------------------------------

def run_marine_powertrain_pack(root):
    input_names = (
        "ENGINE_RPM", "TORQUE_PCT", "COOLANT_TEMP_C", "OIL_PRESS_KPA",
        "LINK_UP", "DT_S", "DATA_AGE_S",
    )
    input_handles = {name: 151 + i for i, name in enumerate(input_names)}
    output_names = (
        "app.marine-powertrain-pack.alarm_level",
        "app.marine-powertrain-pack.rpm_state",
        "app.marine-powertrain-pack.torque_state",
        "app.marine-powertrain-pack.coolant_state",
        "app.marine-powertrain-pack.oil_state",
        "app.marine-powertrain-pack.worst_param",
        "app.marine-powertrain-pack.backlog",
        "app.marine-powertrain-pack.dropped",
        "app.marine-powertrain-pack.event_count",
        "app.marine-powertrain-pack.valid",
    )
    output_handles = {name: 161 + i for i, name in enumerate(output_names)}

    # Independent hand-computed expectations from the pack spec.
    # Default config: rpm warn 1800 / crit 2400 / hyst 100, torque warn 85 /
    # crit 95 / hyst 5, coolant warn 90 / crit 100 / hyst 3, oil LOW crit
    # 200 / warn 350 / hyst 30, ring capacity 128, max age 60 s.
    # publish order: (alarm_level, rpm_state, torque_state, coolant_state,
    #  oil_state, worst_param, backlog, dropped, event_count, valid)
    # input order: (rpm, torque, coolant, oil, link_up, dt_s, data_age_s)
    # alarm: 0 ok / 1 warn / 2 critical / 3 data_invalid;
    # states: 0 ok / 1 warn / 2 critical; worst_param: 0 none, 1 rpm,
    # 2 torque, 3 coolant, 4 oil.
    ticks = [
        # t1 normal: 1500<1800, 60<85, 80<90, 450>350 -> all ok, no event.
        dict(inputs=(1500.0, 60.0, 80.0, 450.0, 1.0, 1.0, 0.0),
             bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0),
             alarm="ok", reason="ok", valid=1),
        # t2 warn: 1900>=1800 -> rpm warn only; worst rpm; ALARM_CHANGE
        # ok->warn = event 1.
        dict(inputs=(1900.0, 60.0, 80.0, 450.0, 1.0, 1.0, 0.0),
             bad=None,
             publish=(1.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 1.0),
             alarm="warn", reason="ok", valid=1),
        # t3 critical: 2500>=2400, 96>=95, 105>=100, 150<=200 -> all crit;
        # worst tie -> rpm; ALARM_CHANGE warn->crit = event 2.
        dict(inputs=(2500.0, 96.0, 105.0, 150.0, 1.0, 1.0, 0.0),
             bad=None,
             publish=(2.0, 2.0, 2.0, 2.0, 2.0, 1.0, 0.0, 0.0, 2.0, 1.0),
             alarm="critical", reason="ok", valid=1),
        # t4 hysteresis hold at critical: 2350>=2300, 91>=90, 98>=97,
        # 220<=230 -> all stay critical, no event.
        dict(inputs=(2350.0, 91.0, 98.0, 220.0, 1.0, 1.0, 0.0),
             bad=None,
             publish=(2.0, 2.0, 2.0, 2.0, 2.0, 1.0, 0.0, 0.0, 2.0, 1.0),
             alarm="critical", reason="ok", valid=1),
        # t5 link down + drop below crit release: 2299->warn, 89->warn,
        # 96->warn, 231->warn; ring write seq1 ts5 alarm1; LINK_DOWN event 3
        # (value backlog 1) then ALARM_CHANGE crit->warn event 4.
        dict(inputs=(2299.0, 89.0, 96.0, 231.0, 0.0, 1.0, 0.0),
             bad=None,
             publish=(1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 0.0, 4.0, 1.0),
             alarm="warn", reason="ok", valid=1),
        # t6 link down warn hold (1900/88/91/340 still warn): ring seq2 ts6,
        # backlog 2, no event.
        dict(inputs=(1900.0, 88.0, 91.0, 340.0, 0.0, 1.0, 0.0),
             bad=None,
             publish=(1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 2.0, 0.0, 4.0, 1.0),
             alarm="warn", reason="ok", valid=1),
        # t7 link down below warn release: 1699<1700, 79<80, 86<87,
        # 381>380 -> all ok; ring seq3 ts7 alarm0; ALARM_CHANGE warn->ok
        # = event 5; backlog 3.
        dict(inputs=(1699.0, 79.0, 86.0, 381.0, 0.0, 1.0, 0.0),
             bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0, 5.0, 1.0),
             alarm="ok", reason="ok", valid=1),
        # t8 bad quality on COOLANT_TEMP_C -> fail closed: alarm
        # data_invalid, latched states all ok preserved, ring untouched
        # (backlog 3), DATA_INVALID edge event 6.
        dict(inputs=(1500.0, 60.0, 80.0, 450.0, 0.0, 1.0, 0.0),
             bad="COOLANT_TEMP_C",
             publish=(3.0, 0.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0, 6.0, 0.0),
             alarm="data_invalid", reason="quality_bad", valid=0),
        # t9 stale sample (age 61 > 60) with link up: still fail closed,
        # already last_invalid so no extra event (6), backlog 3.
        dict(inputs=(1500.0, 60.0, 80.0, 450.0, 1.0, 1.0, 61.0),
             bad=None,
             publish=(3.0, 0.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0, 6.0, 0.0),
             alarm="data_invalid", reason="stale", valid=0),
        # t10 valid recovery link up: all ok, LINK_UP event 7 (value backlog
        # 3), no alarm change, backlog 3 pending undrained, dropped 0.
        dict(inputs=(1500.0, 60.0, 80.0, 450.0, 1.0, 1.0, 0.0),
             bad=None,
             publish=(0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 3.0, 0.0, 7.0, 1.0),
             alarm="ok", reason="ok", valid=1),
    ]

    def scenario(host):
        host.hello()
        for index, tick in enumerate(ticks):
            host.send({"id": 9800 + index, "fn": "app_on_event",
                       "args": {"kind": "tick"}})
            if index == 0:
                for name in input_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": input_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"marine-powertrain-pack resolve input mismatch: "
                            f"{args!r}")
                for name in output_names:
                    args = host.expect_call(
                        "point_resolve",
                        {"handle": output_handles[name], "access": "rw"})
                    if args.get("name") != name:
                        raise HarnessError(
                            f"marine-powertrain-pack resolve output mismatch: "
                            f"{args!r}")
            for name, value in zip(input_names, tick["inputs"]):
                point_quality = "bad" if name == tick["bad"] else "good"
                args = host.expect_call("point_read", {
                    "value": {"float": value},
                    "quality": point_quality,
                    "source_ts": 1720000000000})
                if args.get("handle") != input_handles[name]:
                    raise HarnessError(
                        f"marine-powertrain-pack tick {index + 1} read "
                        f"handle mismatch: {args!r}")
            for name, want in zip(output_names, tick["publish"]):
                args = host.expect_call("point_publish", {})
                sample = args.get("sample") or {}
                value = (sample.get("value") or {}).get("float")
                if args.get("handle") != output_handles[name] or \
                        sample.get("quality") != "good" or \
                        not isinstance(value, (int, float)) or \
                        abs(value - want) > 1e-6:
                    raise HarnessError(
                        f"marine-powertrain-pack tick {index + 1} publish "
                        f"{name} mismatch: {args!r}, want {want}")
            args = host.expect_call("log", {})
            msg = str(args.get("message", ""))
            if not msg.startswith("marine-powertrain-pack ") or \
                    f"alarm={tick['alarm']}" not in msg or \
                    f"reason={tick['reason']}" not in msg or \
                    f"valid={tick['valid']}" not in msg:
                raise HarnessError(
                    f"marine-powertrain-pack tick {index + 1} log mismatch: "
                    f"{args!r}")
            ack = host.recv()
            if ack.get("id") != 9800 + index or ack.get("ok") is not True:
                raise HarnessError(
                    f"marine-powertrain-pack tick {index + 1} ack mismatch: "
                    f"{ack!r}")
        host.app_stop()

    with tempfile.TemporaryDirectory() as tmp:
        exe = _gcc_build(
            root, tmp, "marine-powertrain-pack",
            ["catalog/seeds/marine-powertrain-pack/marine_powertrain_app.c",
             "catalog/seeds/marine-powertrain-pack/marine_powertrain.c",
             "sdk/c/edge_app_sdk.c"],
            ["sdk/c", "catalog/seeds/marine-powertrain-pack",
             LOCAL_INCLUDE],
            libs=[f"{LOCAL_LIB}/libcjson.a", "-lm"])
        run_app(root, [exe, "--fd", "{fd}"], scenario)
    return ("marine-powertrain-pack built, ran, 10 ticks asserted "
            "(normal / rpm warn / all-parameter critical / critical "
            "hysteresis hold / link-down + crit->warn hysteresis / warn "
            "hold / warn->ok release / bad-quality fail-closed hold / "
            "stale fail-closed / link-up recovery backlog 3 with 7 events; "
            "synthetic J1939 sim injection, codec not merged)")


SCENARIOS = {
    "hvac-coldchain-pack": run_hvac_coldchain_pack,
    "marine-powertrain-pack": run_marine_powertrain_pack,
    "basestation-energy-pack": run_basestation_energy_pack,
    "marine-pack": run_marine_pack,
    "water-utility-pack": run_water_utility_pack,
    "carbon-metering-pack": run_carbon_metering_pack,
    "datacenter-pack": run_datacenter_pack,
    "iems-demand-control": run_iems_demand_control,
    "ess-pv-pack": run_ess_pv_pack,
    "ev-station-pack": run_ev_station_pack,
    "coldchain-pack": run_coldchain_pack,
    "irrigation-pack": run_irrigation_pack,
    "mining-oilgas-pack": run_mining_oilgas_pack,
    "microgrid-pack": run_microgrid_pack,
    "taiqu-pack": run_taiqu_pack,
    "waveform-pq": run_waveform_pq,
    "mfg-oee-vibration-pack": run_mfg_oee_vibration_pack,
    "ref-driver": run_ref_driver,
    "ref-connector": run_ref_connector,
    "sidecar-python": run_sidecar_python,
    "sidecar-go": run_sidecar_go,
    "northbound-mqtt": run_northbound_mqtt,
    "northbound-698": run_northbound_698,
    **{f"lang-{lang}": (lambda lang: lambda root:
                         run_lang_sample(root, lang))(lang)
       for lang in ("c", "cpp", "go", "js", "python", "rust")},
}


def run_scenario(root, name):
    fn = SCENARIOS.get(name)
    if fn is None:
        raise HarnessError(f"unknown eapp scenario {name!r}")
    return fn(root)
