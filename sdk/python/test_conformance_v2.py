#!/usr/bin/env python3
"""Replay shared edgeos:app@2.0.0 conformance vectors through the Python SDK."""

import json
import os
import socket
import struct
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from edge_app_sdk import AppSdk, SdkError  # noqa: E402


def load_vectors():
    for prefix in ("", "../", "../../"):
        path = os.path.join(prefix, "sdk/conformance/vectors_v2.json")
        if os.path.exists(path):
            with open(path, "r", encoding="utf-8") as fp:
                return json.load(fp)
    raise SystemExit("cannot find sdk/conformance/vectors_v2.json")


def _read_exact(sock, size):
    chunks = []
    while size:
        chunk = sock.recv(size)
        if not chunk:
            raise ConnectionError("peer closed the connection")
        chunks.append(chunk)
        size -= len(chunk)
    return b"".join(chunks)


def read_frame(sock):
    size = struct.unpack(">I", _read_exact(sock, 4))[0]
    return json.loads(_read_exact(sock, size).decode("utf-8"))


def write_frame(sock, message):
    payload = json.dumps(message, separators=(",", ":")).encode("utf-8")
    sock.sendall(struct.pack(">I", len(payload)) + payload)


class FakeHost(threading.Thread):
    def __init__(self, sock, steps):
        super().__init__(daemon=True)
        self.sock = sock
        self.steps = steps
        self.error = None

    def run(self):
        try:
            for index, step in enumerate(self.steps):
                request = read_frame(self.sock)
                assert request["fn"] == step["fn"], (
                    "step %d fn got %s want %s" % (index, request["fn"], step["fn"])
                )
                assert request["args"] == step["args"], (
                    "step %d args got %r want %r"
                    % (index, request["args"], step["args"])
                )
                expect = step["expect"]
                response = {"id": request["id"]}
                if expect["ok"]:
                    response.update(ok=True, result=expect["result"])
                else:
                    response.update(ok=False, code=expect["code"])
                write_frame(self.sock, response)
        except Exception as exc:
            self.error = exc


def run_vector(vector):
    app_sock, host_sock = socket.socketpair()
    app_sock.settimeout(2)
    sdk = AppSdk(app_sock)
    host = FakeHost(host_sock, vector["steps"])
    host.start()
    failure = []
    for index, step in enumerate(vector["steps"]):
        try:
            expect = step["expect"]
            if expect["ok"]:
                result = sdk.call(step["fn"], step["args"])
                assert result == expect["result"], (
                    "step %d %s result got %r want %r"
                    % (index, step["fn"], result, expect["result"])
                )
            else:
                try:
                    sdk.call(step["fn"], step["args"])
                except SdkError as exc:
                    assert exc.code == expect["code"], (
                        "step %d %s code got %s want %s"
                        % (index, step["fn"], exc.code, expect["code"])
                    )
                else:
                    raise AssertionError(
                        "step %d %s expected %s"
                        % (index, step["fn"], expect["code"])
                    )
        except Exception as exc:
            failure.append(exc)
            break
    sdk.close()
    try:
        host_sock.shutdown(socket.SHUT_RDWR)
    except OSError:
        pass
    host_sock.close()
    host.join(timeout=2)
    if host.is_alive():
        raise AssertionError("fake host did not finish")
    if host.error is not None:
        raise host.error
    if failure:
        raise failure[0]


def main():
    vectors = load_vectors()["vectors"]
    passed = 0
    for vector in vectors:
        try:
            run_vector(vector)
            passed += 1
            print("PASS v2 %s" % vector["name"])
        except Exception as exc:
            print("FAIL v2 %s: %s" % (vector["name"], exc))
    print("sdk v2 conformance (python): %d/%d vectors passed" % (passed, len(vectors)))
    return 0 if passed == len(vectors) else 1


if __name__ == "__main__":
    sys.exit(main())
