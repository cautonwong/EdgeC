#!/usr/bin/env python3
"""EdgeC Python sidecar entry (profile B).

Single-file executable entry: reads ABI v1 frames from fd 3, answers hello,
runs tick callbacks with sync host calls, and exits on app_will_stop.
"""

import json
import socket
import struct
import sys

MAX_FRAME = 1024 * 1024


def read_exact(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError
        data.extend(chunk)
    return bytes(data)


def read_frame(sock):
    (size,) = struct.unpack(">I", read_exact(sock, 4))
    if size > MAX_FRAME:
        raise ValueError("frame too large")
    return json.loads(read_exact(sock, size))


def write_frame(sock, message):
    body = json.dumps(message, separators=(",", ":")).encode()
    if len(body) > MAX_FRAME:
        raise ValueError("frame too large")
    sock.sendall(struct.pack(">I", len(body)) + body)


class Host:
    def __init__(self, sock):
        self.sock = sock
        self.next_id = 1

    def call(self, fn, args):
        request_id = self.next_id
        self.next_id += 1
        write_frame(self.sock, {"id": request_id, "fn": fn, "args": args})
        while True:
            response = read_frame(self.sock)
            if response.get("id") == request_id:
                return response.get("result", {})


def main():
    fd = 3
    args = sys.argv[1:]
    for i, arg in enumerate(args):
        if arg == "--fd" and i + 1 < len(args):
            fd = int(args[i + 1])
    sock = socket.socket(fileno=fd)
    host = Host(sock)
    ticks = 0

    while True:
        try:
            request = read_frame(sock)
        except EOFError:
            break
        fn = request.get("fn")
        if fn == "hello":
            write_frame(
                sock,
                {
                    "id": request.get("id"),
                    "ok": True,
                    "result": {"abi": "1.0.0"},
                },
            )
            continue
        if fn != "app_on_event":
            write_frame(sock, {"id": request.get("id"), "ok": False, "code": "not_supported"})
            continue
        event = request.get("args") or {}
        kind = event.get("kind")
        stopping = False
        if kind == "tick":
            ticks += 1
            if ticks == 1:
                resolved = host.call("point_resolve", {"name": "voltage"})
                sample = host.call("point_read", {"handle": resolved.get("handle", 0)})
                value = sample.get("value", {})
                host.call(
                    "log",
                    {
                        "level": "info",
                        "message": "python resolve handle=%s access=%s value=%s"
                        % (
                            resolved.get("handle"),
                            resolved.get("access"),
                            value.get("float", value),
                        ),
                    },
                )
            now = host.call("now", {})
            host.call(
                "log",
                {
                    "level": "info",
                    "message": "python heartbeat tick=%d now_ms=%d"
                    % (ticks, now.get("now_ms", 0)),
                },
            )
        elif kind == "app_will_stop":
            host.call("log", {"level": "info", "message": "python stopping"})
            stopping = True
        write_frame(sock, {"id": request.get("id")})
        if stopping:
            break

    sock.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
