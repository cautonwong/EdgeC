#!/usr/bin/env python3
"""Shared-tier execution-profile demo (profile C): one process, two apps.

Builds examples/shared-tier/host.c (embedded QuickJS), spawns ONE host process
with two inherited socketpairs (fd 3 for app A, fd 4 for app B, duped by the
parent), and drives the app-host ABI on both channels: hello/ack, app_on_event
tick, edgeos.log/now callbacks, and app_will_stop.

Default behavior (also selected by --selftest) runs two phases, both required:

  clean  hello + 3 ticks + graceful stop on both channels; asserts one PID
         hosts both apps, both ABI acks arrive, heartbeats are logged, exit 0.
  fault  app A raises inside app_on_event; asserts the whole host process
         exits nonzero and BOTH channel sockets close (shared fault domain).

Exit code is the ctest guardrail: 0 only when both phases pass.
--fault runs only the fault-injection phase.
"""

import argparse
import json
import os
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
BUILD = Path("/tmp/edgec-build/shared-tier")
HOST_BIN = BUILD / "shared-tier-host"
SCRIPTS = [ROOT / "examples/shared-tier/app_a.js",
           ROOT / "examples/shared-tier/app_b.js"]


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


def build_host():
    BUILD.mkdir(parents=True, exist_ok=True)
    cmd = [
        "cc", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-O2",
        "-I", str(ROOT / ".local/linux-x86_64/include"),
        "-o", str(HOST_BIN),
        str(ROOT / "examples/shared-tier/host.c"),
        str(ROOT / ".local/linux-x86_64/lib/libquickjs.a"),
        "-lm", "-lpthread", "-ldl",
    ]
    print("+ " + " ".join(cmd), flush=True)
    subprocess.run(cmd, check=True)


def fill_fd(want):
    """Keep fd 3/4 occupied so socketpair() never returns them."""
    fd = os.open(os.devnull, os.O_RDONLY)
    if fd != want:
        os.dup2(fd, want, inheritable=False)
        os.close(fd)
    else:
        os.set_inheritable(want, False)


def spawn_host():
    """One Popen; the child inherits fd 3 (app A) and fd 4 (app B)."""
    fill_fd(3)
    fill_fd(4)
    parents = []
    for want in (3, 4):
        parent, child = socket.socketpair()
        os.dup2(child.fileno(), want, inheritable=True)
        child.close()
        parents.append(parent)
    try:
        process = subprocess.Popen(
            [str(HOST_BIN), "--script-a", str(SCRIPTS[0]),
             "--script-b", str(SCRIPTS[1])],
            cwd=str(ROOT), pass_fds=(3, 4),
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    finally:
        fill_fd(3)
        fill_fd(4)
    return process, parents


def finish(process, timeout):
    try:
        out, err = process.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        out, err = process.communicate()
        raise DemoError("host PID %d did not exit within %.0fs"
                        % (process.pid, timeout))
    return out.decode("utf-8", "replace"), err.decode("utf-8", "replace")


def vm_rss(pid):
    try:
        with open("/proc/%d/status" % pid, encoding="utf-8") as fp:
            for line in fp:
                if line.startswith("VmRSS:"):
                    return line.split()[1] + " kB"
    except OSError:
        pass
    return "-"


def thread_count(pid):
    try:
        return str(len(os.listdir("/proc/%d/task" % pid)))
    except OSError:
        return "-"


class Channel:
    """Product-side end of one inherited fd: host calls plus request/ack."""

    def __init__(self, app_id, fd_label, sock):
        self.app_id = app_id
        self.fd_label = fd_label
        self.sock = sock
        self.next_id = 1
        self.responses = {}
        self.cond = threading.Condition()
        self.write_lock = threading.Lock()
        self.closed = False
        self.closed_at = None
        self.calls = {}
        self.logs = []
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def _send(self, message):
        with self.write_lock:
            self.sock.sendall(encode_frame(message))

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
                                    % (self.app_id, fn, request_id))
                if self.closed:
                    raise DemoError("%s: channel closed while waiting for %s "
                                    "id=%d" % (self.app_id, fn, request_id))
                self.cond.wait(remaining)
            return self.responses.pop(request_id)

    def send_event(self, kind):
        with self.cond:
            request_id = self.next_id
            self.next_id += 1
        self._send({"id": request_id, "fn": "app_on_event",
                    "args": {"kind": kind, "now_ms": int(time.time() * 1000)}})
        return request_id

    def wait_closed(self, timeout=2.0):
        deadline = time.monotonic() + timeout
        with self.cond:
            while not self.closed:
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    return False
                self.cond.wait(remaining)
        return True

    def _handle_request(self, message):
        request_id = message.get("id")
        fn = message.get("fn")
        args = message.get("args") or {}
        with self.cond:
            self.calls[fn] = self.calls.get(fn, 0) + 1
        if fn == "log":
            with self.cond:
                self.logs.append((args.get("level"), args.get("message")))
            result = {}
        elif fn == "now":
            result = {"now_ms": int(time.time() * 1000)}
        else:
            self._send({"id": request_id, "ok": False, "code": "not_found"})
            return
        self._send({"id": request_id, "ok": True, "result": result})

    def _read_loop(self):
        try:
            while True:
                message = read_frame(self.sock)
                if "fn" in message:
                    self._handle_request(message)
                else:
                    with self.cond:
                        self.responses[message.get("id")] = message
                        self.cond.notify_all()
        except (ConnectionError, OSError, DemoError, ValueError):
            pass
        with self.cond:
            self.closed = True
            self.closed_at = time.monotonic()
            self.cond.notify_all()

    def close(self):
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.sock.close()
        self.reader.join(timeout=1.0)


def print_process_table(process, channels):
    rows = [("PID", "APPS", "CHANNELS", "ALIVE", "THREADS", "VmRSS")]
    alive = "yes" if process.poll() is None else "no"
    rows.append((
        str(process.pid),
        ", ".join(ch.app_id for ch in channels),
        ", ".join(ch.fd_label for ch in channels),
        alive,
        thread_count(process.pid),
        vm_rss(process.pid),
    ))
    widths = [max(len(str(row[i])) for row in rows) for i in range(len(rows[0]))]
    for row in rows:
        print("  ".join(str(value).ljust(widths[i])
                        for i, value in enumerate(row)))
    print("one OS process -> both apps share PID %d" % process.pid)


def start_session():
    process, sockets = spawn_host()
    channels = [Channel("app_a", "fd 3", sockets[0]),
                Channel("app_b", "fd 4", sockets[1])]
    return process, channels


def stop_session(process, channels):
    for channel in channels:
        channel.close()
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def hello_all(channels):
    for channel in channels:
        response = channel.request(
            "hello", {"abi": ABI_VERSION, "app_id": channel.app_id})
        result = response.get("result") or {}
        if not response.get("ok") or result.get("abi") != ABI_VERSION:
            raise DemoError("%s hello failed: %r" % (channel.app_id, response))


def phase_clean():
    print("\n=== phase 1: clean (one process, two apps) ===", flush=True)
    process, channels = start_session()
    try:
        hello_all(channels)
        print("hello: 2/2 apps acked abi=%s" % ABI_VERSION, flush=True)
        for _ in range(3):
            for channel in channels:
                ack = channel.request("app_on_event", {"kind": "tick",
                                                       "now_ms": int(time.time() * 1000)})
                if "id" not in ack:
                    raise DemoError("%s tick ack malformed: %r"
                                    % (channel.app_id, ack))
        print("ticks: 3 rounds x 2 apps", flush=True)

        print("\n--- process table (after 3 ticks) ---")
        print_process_table(process, channels)

        for channel in channels:
            channel.request("app_on_event", {"kind": "app_will_stop"})
        out, err = finish(process, 5.0)
        if out.strip():
            print("host stdout: " + out.strip())
        if err.strip():
            print("host stderr: " + err.strip())
        if process.returncode != 0:
            raise DemoError("host exit code %d after graceful stop"
                            % process.returncode)
        if "pid=%d" % process.pid not in out:
            raise DemoError("host did not report its PID %d" % process.pid)
        for channel in channels:
            if not channel.wait_closed(2.0):
                raise DemoError("%s channel did not close after host exit"
                                % channel.app_id)
            heartbeats = sum(1 for _, message in channel.logs
                             if "heartbeat" in (message or ""))
            stops = sum(1 for _, message in channel.logs
                        if "stopping" in (message or ""))
            if heartbeats < 3:
                raise DemoError("%s: %d heartbeat logs, want >= 3"
                                % (channel.app_id, heartbeats))
            if channel.calls.get("now", 0) < 3:
                raise DemoError("%s: %d now calls, want >= 3"
                                % (channel.app_id, channel.calls.get("now", 0)))
            if stops < 1:
                raise DemoError("%s: missing app_will_stop log" % channel.app_id)
        print("stop: both channels acked app_will_stop, host pid %d exit 0"
              % process.pid)
        print("clean phase PASS: 1 PID, 2 apps, hello + 3 ticks + graceful stop")
    finally:
        stop_session(process, channels)


def phase_fault():
    print("\n=== phase 2: fault (app_a throws -> both apps die) ===", flush=True)
    process, channels = start_session()
    channel_a, channel_b = channels
    try:
        hello_all(channels)
        for channel in channels:
            channel.request("app_on_event", {"kind": "tick",
                                             "now_ms": int(time.time() * 1000)})
        print("baseline: app_a and app_b completed hello + 1 tick", flush=True)

        injected_at = time.monotonic()
        try:
            event_id = channel_a.send_event("fault")
        except OSError as exc:
            raise DemoError("could not inject fault into app_a: %s" % exc)
        out, err = finish(process, 5.0)
        closed_a = channel_a.wait_closed(2.0)
        closed_b = channel_b.wait_closed(2.0)

        print("\n--- fault evidence ---")
        print("inject: app_a app_on_event(id=%d, kind=fault) throws"
              % event_id)
        print("host:   pid %d exited code %s (nonzero)"
              % (process.pid, process.returncode))
        for channel, closed in ((channel_a, closed_a), (channel_b, closed_b)):
            elapsed = ("%.1f ms" % ((channel.closed_at - injected_at) * 1000.0)
                       if channel.closed_at else "-")
            print("channel %-5s (%s): closed=%s after %s"
                  % (channel.fd_label, channel.app_id,
                     "yes" if closed else "no", elapsed))
        print("note: app_b received no fault event; it died with the host")
        if out.strip():
            print("host stdout: " + out.strip())
        if err.strip():
            print("host stderr: " + err.strip())
        if process.returncode == 0:
            raise DemoError("host exited 0 after app_a fault; expected nonzero")
        if not closed_a or not closed_b:
            raise DemoError("fault closed channels A=%s B=%s; want both"
                            % (closed_a, closed_b))
        delta_ms = abs(channel_a.closed_at - channel_b.closed_at) * 1000.0
        print("both app channels closed within %.1f ms of each other: "
              "两个应用同生共死" % delta_ms)
        print("fault phase PASS: shared fault domain observed")
    finally:
        stop_session(process, channels)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--selftest", action="store_true",
                        help="run clean + fault phases (default behavior)")
    parser.add_argument("--fault", action="store_true",
                        help="run only the fault-injection phase")
    args = parser.parse_args()

    try:
        build_host()
    except (OSError, subprocess.CalledProcessError) as exc:
        print("build failed: %s" % exc)
        return 1

    failures = []
    phases = [phase_fault] if args.fault else [phase_clean, phase_fault]
    for phase in phases:
        try:
            phase()
        except DemoError as exc:
            failures.append(str(exc))
            print("FAIL: %s" % exc)
    if failures:
        print("\nSHARED TIER SELFTEST FAIL")
        for failure in failures:
            print("  - %s" % failure)
        return 1
    if args.fault:
        print("\nSHARED TIER FAULT DEMO PASS")
    else:
        print("\nSHARED TIER SELFTEST PASS: one PID, two apps, shared fault domain")
    return 0


if __name__ == "__main__":
    sys.exit(main())
