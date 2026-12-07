#!/usr/bin/env python3
"""Run the EdgeC sidecar execution-profile demo.

Builds the Go and QuickJS example apps, starts Go, Python and QuickJS as three
resident sidecar processes with an inherited fd 3 socketpair, drives hello and
three ticks, prints the process table and message trace, then asks every app to
stop and checks for a clean exit. Default behavior (also selected by
--selftest) is the run; --verbose prints each message as it happens.
"""

import argparse
import json
import os
import secrets
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

MAX_FRAME = 1024 * 1024
ABI_VERSION = "1.0.0"
ROOT = Path(__file__).resolve().parents[2]
BUILD = Path("/tmp/edgec-build/sidecar-profiles/bin")


class DemoError(Exception):
    pass


def read_exact(sock, size):
    chunks = []
    while size:
        chunk = sock.recv(size)
        if not chunk:
            raise ConnectionError("peer closed the connection")
        chunks.append(chunk)
        size -= len(chunk)
    return b"".join(chunks)


def read_frame(sock):
    (size,) = struct.unpack(">I", read_exact(sock, 4))
    if size > MAX_FRAME:
        raise DemoError("frame too large: %d" % size)
    return json.loads(read_exact(sock, size).decode("utf-8"))


def encode_frame(message):
    body = json.dumps(message, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    if len(body) > MAX_FRAME:
        raise DemoError("frame too large: %d" % len(body))
    return struct.pack(">I", len(body)) + body


def describe(message):
    if "fn" in message:
        fn = message.get("fn")
        request_id = message.get("id")
        args = message.get("args") or {}
        if fn == "hello":
            return "hello id=%s app_id=%s" % (request_id, args.get("app_id"))
        if fn == "app_on_event":
            return "app_on_event id=%s kind=%s" % (request_id, args.get("kind"))
        if fn == "log":
            text = str(args.get("message", ""))
            if len(text) > 64:
                text = text[:61] + "..."
            return "log id=%s level=%s message=%s" % (
                request_id, args.get("level"), text)
        if fn == "point_read":
            return "point_read id=%s handle=%s" % (request_id, args.get("handle"))
        if fn == "point_resolve":
            return "point_resolve id=%s name=%s" % (request_id, args.get("name"))
        return "%s id=%s" % (fn, request_id)

    request_id = message.get("id")
    if "ok" in message:
        result = message.get("result") or {}
        if "abi" in result:
            return "result id=%s ok=true abi=%s" % (request_id, result["abi"])
        if "now_ms" in result:
            return "result id=%s ok=true now_ms=%s" % (request_id, result["now_ms"])
        if "value" in result:
            return "result id=%s ok=true value=%s" % (request_id, result["value"])
        if "handle" in result:
            return "result id=%s ok=true handle=%s" % (request_id, result["handle"])
        return "result id=%s ok=true" % request_id
    return "ack id=%s" % request_id


class Host:
    def __init__(self, verbose):
        self.verbose = verbose
        self.start = time.monotonic()
        self.lock = threading.Lock()
        self.trace = []
        self.calls = {}
        self.logs = []

    def elapsed_ms(self):
        return (time.monotonic() - self.start) * 1000.0

    @staticmethod
    def now_ms():
        return int(time.time() * 1000)

    def record(self, language, direction, text):
        line = "[%8.1fms] %-7s %s %s" % (
            self.elapsed_ms(), language, direction, text)
        with self.lock:
            self.trace.append(line)
        if self.verbose:
            print(line, flush=True)

    def count(self, app_id, fn):
        with self.lock:
            self.calls[(app_id, fn)] = self.calls.get((app_id, fn), 0) + 1

    def trace_count(self):
        with self.lock:
            return len(self.trace)

    def print_trace(self):
        with self.lock:
            lines = list(self.trace)
        for line in lines:
            print(line)


class Sidecar:
    def __init__(self, app, process, sock, host):
        self.app = app
        self.process = process
        self.sock = sock
        self.host = host
        self.next_id = 1
        self.responses = {}
        self.cond = threading.Condition()
        self.write_lock = threading.Lock()
        self.closed = False
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def _send(self, message):
        with self.write_lock:
            self.sock.sendall(encode_frame(message))
        self.host.record(self.app["language"], "H->A", describe(message))

    def request(self, fn, args, timeout=5.0):
        with self.cond:
            request_id = self.next_id
            self.next_id += 1
        self._send({"id": request_id, "fn": fn, "args": args})
        deadline = time.monotonic() + timeout
        with self.cond:
            while request_id not in self.responses:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise DemoError("%s: timeout waiting for %s id=%d"
                                    % (self.app["id"], fn, request_id))
                self.cond.wait(remaining)
            return self.responses.pop(request_id)

    def _handle_request(self, message):
        request_id = message.get("id")
        fn = message.get("fn")
        args = message.get("args") or {}
        self.host.count(self.app["id"], fn)
        if fn == "log":
            with self.host.lock:
                self.host.logs.append(
                    (self.app["id"], args.get("level"), args.get("message")))
            result = {}
        elif fn == "now":
            result = {"now_ms": self.host.now_ms()}
        elif fn == "point_read":
            result = {
                "value": {"float": 220.5},
                "quality": "good",
                "source_ts": self.host.now_ms(),
            }
        elif fn == "point_resolve":
            result = {"handle": 7, "access": "read"}
        else:
            self._send({"id": request_id, "ok": False, "code": "not_found"})
            return
        self._send({"id": request_id, "ok": True, "result": result})

    def _read_loop(self):
        while not self.closed:
            try:
                message = read_frame(self.sock)
            except (ConnectionError, OSError, DemoError, ValueError):
                break
            self.host.record(self.app["language"], "A->H", describe(message))
            if "fn" in message:
                self._handle_request(message)
            else:
                with self.cond:
                    self.responses[message.get("id")] = message
                    self.cond.notify_all()

    def close(self):
        self.closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()
        self.reader.join(timeout=1.0)


def reserve_fd3():
    """Keep fd 3 occupied so socketpair() never hands it to the parent end."""
    fd = os.open(os.devnull, os.O_RDONLY)
    if fd != 3:
        os.dup2(fd, 3)
        os.close(fd)
    return os.dup(3)


def spawn(cmd, null_src):
    parent, child = socket.socketpair()
    os.dup2(child.fileno(), 3, inheritable=True)
    child.close()
    try:
        process = subprocess.Popen(cmd, cwd=str(ROOT), pass_fds=(3,))
    finally:
        os.dup2(null_src, 3)
    return process, parent


def build_apps(verbose):
    BUILD.mkdir(parents=True, exist_ok=True)
    go_bin = BUILD / "go-sidecar"
    quickjs_bin = BUILD / "quickjs-host"
    go_cmd = ["go", "build", "-o", str(go_bin), "."]
    cc_cmd = [
        "cc", "-O2",
        "-I", str(ROOT / ".local/linux-x86_64/include"),
        "-o", str(quickjs_bin),
        str(ROOT / "examples/sidecar/quickjs/host.c"),
        str(ROOT / ".local/linux-x86_64/lib/libquickjs.a"),
        "-lm", "-lpthread", "-ldl",
    ]
    for cmd, cwd in ((go_cmd, ROOT / "examples/sidecar/go"), (cc_cmd, None)):
        if verbose:
            print("+ " + " ".join(cmd), flush=True)
        subprocess.run(cmd, cwd=cwd, check=True)
    return {"go": go_bin, "quickjs": quickjs_bin}


def vm_rss(pid):
    try:
        with open("/proc/%d/status" % pid, encoding="utf-8") as fp:
            for line in fp:
                if line.startswith("VmRSS:"):
                    return line.split()[1] + " kB"
    except OSError:
        pass
    return "-"


def print_process_table(apps):
    rows = [("PID", "LANGUAGE", "PROFILE", "ALIVE", "VmRSS")]
    for app in apps:
        process = app["process"]
        rows.append((
            str(process.pid),
            app["language"],
            app["profile"],
            "yes" if process.poll() is None else "no",
            vm_rss(process.pid),
        ))
    widths = [max(len(str(row[i])) for row in rows) for i in range(5)]
    for row in rows:
        print("  ".join(str(value).ljust(widths[i])
                        for i, value in enumerate(row)))


def run(verbose):
    null_src = reserve_fd3()
    host = Host(verbose)
    failures = []
    apps = []
    print("=== EdgeC sidecar demo (profile B: one OS process per app) ===")
    try:
        bins = build_apps(verbose)
    except (OSError, subprocess.CalledProcessError) as exc:
        print("build failed: %s" % exc)
        return 1
    print("build: go-sidecar + quickjs-host ok")

    specs = [
        {"id": "demo-go", "language": "Go", "profile": "B sidecar",
         "cmd": [str(bins["go"]), "--fd", "3"]},
        {"id": "demo-python", "language": "Python", "profile": "B sidecar",
         "cmd": [sys.executable, str(ROOT / "examples/sidecar/python/app.py"),
                 "--fd", "3"]},
        {"id": "demo-quickjs", "language": "QuickJS", "profile": "B sidecar",
         "cmd": [str(bins["quickjs"]), "--fd", "3",
                 "--script", str(ROOT / "examples/sidecar/quickjs/app.js")]},
    ]

    try:
        for spec in specs:
            try:
                process, sock = spawn(spec["cmd"], null_src)
            except (OSError, subprocess.SubprocessError) as exc:
                failures.append("%s spawn: %s" % (spec["id"], exc))
                break
            app = dict(spec)
            app["process"] = process
            app["sidecar"] = Sidecar(spec, process, sock, host)
            apps.append(app)

        if len(apps) == len(specs) and not failures:
            for app in apps:
                token = secrets.token_hex(16)  # 32 hex chars, never printed
                response = app["sidecar"].request(
                    "hello",
                    {"instance_token": token, "abi": ABI_VERSION,
                     "app_id": app["id"]},
                    timeout=5.0,
                )
                del token
                if not response.get("ok") or \
                        (response.get("result") or {}).get("abi") != ABI_VERSION:
                    failures.append("%s hello: %r" % (app["id"], response))
            if not failures:
                print("hello: 3/3 apps acked abi=%s" % ABI_VERSION)

        if not failures:
            for _ in range(3):
                for app in apps:
                    try:
                        app["sidecar"].request(
                            "app_on_event",
                            {"kind": "tick", "now_ms": host.now_ms()},
                            timeout=5.0,
                        )
                    except DemoError as exc:
                        failures.append(str(exc))
                time.sleep(0.5)
            print("ticks: 3 rounds x 3 apps")

        print("\n--- process table (after 3 ticks) ---")
        print_process_table(apps)
        print("\n--- message trace ---")
        host.print_trace()
        print("--- end trace (%d messages) ---" % host.trace_count())

        for app in apps:
            if app["process"].poll() is not None:
                failures.append("%s exited early with %s"
                                % (app["id"], app["process"].returncode))

        print("\n--- shutdown ---")
        for app in apps:
            acked = True
            try:
                app["sidecar"].request(
                    "app_on_event", {"kind": "app_will_stop"}, timeout=5.0)
            except DemoError as exc:
                acked = False
                failures.append(str(exc))
            process = app["process"]
            try:
                code = process.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                process.terminate()
                try:
                    code = process.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    process.kill()
                    code = process.wait(timeout=2.0)
            print("%-13s ack=%s exit=%s"
                  % (app["id"], "yes" if acked else "no", code))
            if code != 0:
                failures.append("%s exit code %s" % (app["id"], code))

        for app in apps:
            app_id = app["id"]
            if host.calls.get((app_id, "now"), 0) < 3:
                failures.append("%s: fewer than 3 now calls" % app_id)
            if host.calls.get((app_id, "log"), 0) < 3:
                failures.append("%s: fewer than 3 log calls" % app_id)
            if host.calls.get((app_id, "point_read"), 0) < 1:
                failures.append("%s: no point_read call" % app_id)
        for app in apps[:2]:
            if host.calls.get((app["id"], "point_resolve"), 0) < 1:
                failures.append("%s: no point_resolve call" % app["id"])

        if failures:
            print("\nSIDECAR DEMO FAIL")
            for failure in failures:
                print("  - %s" % failure)
            return 1
        print("\nSIDECAR DEMO PASS: 3 resident sidecars, hello + 3 ticks + graceful stop")
        return 0
    finally:
        for app in apps:
            app["sidecar"].close()
            if app["process"].poll() is None:
                app["process"].terminate()
                try:
                    app["process"].wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    app["process"].kill()
                    app["process"].wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--selftest", action="store_true",
                        help="run the built-in demo (default behavior)")
    parser.add_argument("--verbose", action="store_true",
                        help="print build commands and messages as they happen")
    args = parser.parse_args()
    return run(args.verbose)


if __name__ == "__main__":
    sys.exit(main())
