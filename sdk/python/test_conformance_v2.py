#!/usr/bin/env python3
"""Replay shared edgeos:app@2.0.0 conformance vectors through the Python SDK."""

import json
import os
import socket
import struct
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from edge_app_sdk import AppSdk, SdkError, decode_value  # noqa: E402


def load_vectors():
    roots = []
    if os.environ.get("EDGEC_SOURCE_DIR"):
        roots.append(os.environ["EDGEC_SOURCE_DIR"])
    roots.extend(["", "../", "../../"])
    for prefix in roots:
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


def call_typed(sdk, step):
    fn = step["fn"]
    args = step["args"]
    if fn == "point_publish_batch":
        return {"count": sdk.point_publish_batch(args["items"])}
    if fn == "health_report":
        sdk.health_report(args["status"], args["error_count"], args.get("detail"))
        return {}
    if fn == "command_ack":
        sdk.command_ack(args["ack"])
        return {}
    if fn == "command_submit":
        return {
            "req_id": sdk.command_submit(
                args["handle"], decode_value(args["value"]), args["req_id"]
            )
        }
    if fn == "stream_pull":
        return {"records": sdk.stream_pull(args["after_cursor"], args["limit"])}
    if fn == "stream_ack":
        sdk.stream_ack(args["cursor"])
        return {}
    if fn == "secret_get":
        return {"value": sdk.secret_get(args["key"])}
    if fn == "alarm_raise":
        sdk.alarm_raise(args["code"], args["severity"], args["detail"])
        return {}
    if fn == "alarm_clear":
        sdk.alarm_clear(args["code"])
        return {}
    if fn == "point_history_query":
        return {
            "rows": sdk.point_history_query(
                args["handle"], args["start_ms"], args["end_ms"], args["max_rows"]
            )
        }
    if fn == "action_ack":
        sdk.action_ack(args["ack"])
        return {}
    raise AssertionError("unknown typed v2 function %s" % fn)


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
                result = call_typed(sdk, step)
                assert result == expect["result"], (
                    "step %d %s result got %r want %r"
                    % (index, step["fn"], result, expect["result"])
                )
            else:
                try:
                    call_typed(sdk, step)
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
