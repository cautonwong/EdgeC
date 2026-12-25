"""Thin client for the frozen EdgeC app host ABI v1.

Wire format is one request/response per message: a 4-byte big-endian length
prefix followed by UTF-8 JSON. See sdk/README.md for the contract.
"""

import json
import struct

from edge_app_abi import (
    FN_LOG,
    FN_NOW,
    FN_POINT_PUBLISH,
    FN_POINT_READ,
    FN_POINT_RESOLVE,
    FN_POINT_SUBSCRIBE,
)
from edge_app_abi_v2 import (
    FN_ACTION_ACK,
    FN_ALARM_CLEAR,
    FN_ALARM_RAISE,
    FN_COMMAND_ACK,
    FN_COMMAND_SUBMIT,
    FN_HEALTH_REPORT,
    FN_KV_DELETE,
    FN_KV_GET,
    FN_KV_SET,
    FN_POINT_HISTORY_QUERY,
    FN_POINT_LIST,
    FN_POINT_PUBLISH_BATCH,
    FN_POINT_READ_BATCH,
    FN_SECRET_GET,
    FN_STREAM_ACK,
    FN_STREAM_PULL,
)

ABI_VERSION = "1.0.0"
MAX_FRAME_BYTES = 1 << 20


class SdkError(Exception):
    """A typed host error. `code` keeps the original DENIED_* value."""

    def __init__(self, code):
        super().__init__(code)
        self.code = code


def encode_value(value):
    if isinstance(value, bool):
        return {"boolean": value}
    if isinstance(value, int):
        return {"integer": value}
    if isinstance(value, float):
        return {"float": value}
    if isinstance(value, str):
        return {"text": value}
    raise TypeError("unsupported point value: %s" % type(value).__name__)


def decode_value(encoded):
    for kind in ("float", "integer", "boolean", "text"):
        if kind in encoded:
            return encoded[kind]
    raise SdkError("protocol")


def _read_exact(sock, size):
    chunks = []
    while size:
        chunk = sock.recv(size)
        if not chunk:
            raise ConnectionError("host closed the connection")
        chunks.append(chunk)
        size -= len(chunk)
    return b"".join(chunks)


def read_frame(sock):
    (size,) = struct.unpack(">I", _read_exact(sock, 4))
    if size == 0 or size > MAX_FRAME_BYTES:
        raise SdkError("protocol")
    return json.loads(_read_exact(sock, size).decode("utf-8"))


def write_frame(sock, message):
    payload = json.dumps(message, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    sock.sendall(struct.pack(">I", len(payload)) + payload)


class AppSdk:
    def __init__(self, sock):
        self._sock = sock
        self._next_id = 1
        self._exports = {}

    def close(self):
        self._sock.close()

    def set_exports(self, init=None, on_event=None, stop=None):
        self._exports = {"app_init": init, "app_on_event": on_event, "app_stop": stop}

    def dispatch(self, request):
        request_id = request.get("id", 0)
        fn = request.get("fn")
        args = request.get("args") or {}
        if fn == "hello":
            return {"id": request_id, "ok": True, "result": {"abi": ABI_VERSION}}
        handler = self._exports.get(fn)
        if handler is None:
            return {"id": request_id, "ok": False, "code": "not_found"}
        if fn == "app_on_event":
            handler(args)
        else:
            handler()
        return {"id": request_id, "ok": True, "result": {}}

    def _call(self, fn, args):
        request_id = self._next_id
        self._next_id += 1
        write_frame(self._sock, {"id": request_id, "fn": fn, "args": args})
        events = []
        while True:
            response = read_frame(self._sock)
            # Host event ids and call ids are independent sequences; match by fn.
            if response.get("fn") == "app_on_event":
                if len(events) == 16:
                    events.pop(0)
                events.append(response)
                continue
            if response.get("id") != request_id:
                raise SdkError("protocol")
            break
        for event in events:
            self.dispatch(event)
            write_frame(self._sock, {"id": event.get("id")})
        if not response.get("ok"):
            raise SdkError(response.get("code", "internal"))
        return response.get("result", {})

    def point_resolve(self, name):
        result = self._call(FN_POINT_RESOLVE, {"name": name})
        return result["handle"], result["access"]

    def point_read(self, handle):
        result = self._call(FN_POINT_READ, {"handle": handle})
        return decode_value(result["value"]), result["quality"], result.get("source_ts", 0)

    def point_subscribe(self, handle, deadband=0.0, min_interval_ms=0, max_interval_ms=0):
        result = self._call(
            FN_POINT_SUBSCRIBE,
            {
                "handle": handle,
                "deadband": deadband,
                "min_interval_ms": min_interval_ms,
                "max_interval_ms": max_interval_ms,
            },
        )
        return result["subscription"]

    def point_publish(self, handle, value, quality="good", source_ts=0):
        self._call(
            FN_POINT_PUBLISH,
            {
                "handle": handle,
                "sample": {
                    "value": encode_value(value),
                    "quality": quality,
                    "source_ts": source_ts,
                },
            },
        )

    def log(self, level, message):
        self._call(FN_LOG, {"level": level, "message": message})

    def now(self):
        return self._call(FN_NOW, {})["now_ms"]

    def call(self, fn, args):
        """Generic v2-capable host call; returns the JSON result object."""
        return self._call(fn, args)

    # edgeos:app@2.0.0 host-v2 methods (additive over frozen v1).
    def point_publish_batch(self, items):
        return self._call(FN_POINT_PUBLISH_BATCH, {"items": items})["count"]

    def health_report(self, status, error_count, detail=None):
        self._call(
            FN_HEALTH_REPORT,
            {"status": status, "error_count": error_count, "detail": detail},
        )

    def command_ack(self, ack):
        self._call(FN_COMMAND_ACK, {"ack": ack})

    def command_submit(self, handle, value, req_id):
        result = self._call(
            FN_COMMAND_SUBMIT,
            {"handle": handle, "value": encode_value(value), "req_id": req_id},
        )
        return result["req_id"]

    def stream_pull(self, after_cursor, limit):
        result = self._call(
            FN_STREAM_PULL, {"after_cursor": after_cursor, "limit": limit}
        )
        return result.get("records", [])

    def stream_ack(self, cursor):
        self._call(FN_STREAM_ACK, {"cursor": cursor})

    def secret_get(self, key):
        return self._call(FN_SECRET_GET, {"key": key})["value"]

    def alarm_raise(self, code, severity, detail):
        self._call(
            FN_ALARM_RAISE,
            {"code": code, "severity": severity, "detail": detail},
        )

    def alarm_clear(self, code):
        self._call(FN_ALARM_CLEAR, {"code": code})

    def point_history_query(self, handle, start_ms, end_ms, max_rows):
        result = self._call(
            FN_POINT_HISTORY_QUERY,
            {
                "handle": handle,
                "start_ms": start_ms,
                "end_ms": end_ms,
                "max_rows": max_rows,
            },
        )
        return result.get("rows", [])

    def action_ack(self, ack):
        self._call(FN_ACTION_ACK, {"ack": ack})

    # v2.1 typed wrappers (point_read_batch / point_list / KV).
    def point_read_batch(self, handles):
        result = self._call(FN_POINT_READ_BATCH, {"handles": list(handles)})
        items = []
        for item in result.get("items", []):
            sample = item.get("sample", {})
            items.append(
                {
                    "handle": item.get("handle", 0),
                    "value": decode_value(sample.get("value", {})),
                    "quality": sample.get("quality", ""),
                    "source_ts": sample.get("source_ts", 0),
                }
            )
        return items

    def point_list(self, offset, limit):
        result = self._call(FN_POINT_LIST, {"offset": offset, "limit": limit})
        return result.get("points", [])

    def kv_get(self, key):
        return self._call(FN_KV_GET, {"key": key})["value"]

    def kv_set(self, key, value):
        self._call(FN_KV_SET, {"key": key, "value": value})

    def kv_delete(self, key):
        self._call(FN_KV_DELETE, {"key": key})
