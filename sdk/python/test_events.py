#!/usr/bin/env python3
"""Focused regression tests for interleaved host events in the Python SDK."""

import os
import socket
import struct
import sys
import threading
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from edge_app_sdk import AppSdk, SdkError, read_frame, write_frame  # noqa: E402


class InterleavedEventsTest(unittest.TestCase):
    def test_events_during_call_are_dispatched_and_acked(self):
        app_sock, host_sock = socket.socketpair()
        app_sock.settimeout(2)
        host_sock.settimeout(2)
        host_error = []

        def fake_host():
            try:
                request = read_frame(host_sock)
                self.assertEqual(request["fn"], "point_read")
                write_frame(
                    host_sock,
                    {
                        "id": 101,
                        "fn": "app_on_event",
                        "args": {"kind": "point_change", "point": 7, "payload": "first"},
                    },
                )
                write_frame(
                    host_sock,
                    {
                        "id": 102,
                        "fn": "app_on_event",
                        "args": {"kind": "tick", "point": None, "payload": "second"},
                    },
                )
                write_frame(
                    host_sock,
                    {
                        "id": request["id"],
                        "ok": True,
                        "result": {
                            "value": {"float": 2.5},
                            "quality": "good",
                            "source_ts": 9,
                        },
                    },
                )
                for want_id in (101, 102):
                    ack = read_frame(host_sock)
                    self.assertEqual(ack["id"], want_id)
                second = read_frame(host_sock)
                self.assertEqual(second["fn"], "now")
                write_frame(
                    host_sock,
                    {"id": second["id"], "ok": True, "result": {"now_ms": 123}},
                )
            except Exception as exc:  # surfaced by the test thread
                host_error.append(exc)

        host = threading.Thread(target=fake_host, daemon=True)
        sdk = AppSdk(app_sock)
        events = []
        sdk.set_exports(on_event=lambda event: events.append(event))
        host.start()

        self.assertEqual(sdk.point_read(7), (2.5, "good", 9))
        self.assertEqual(sdk.now(), 123)

        host.join(timeout=3)
        self.assertFalse(host.is_alive(), "fake host did not finish")
        if host_error:
            raise host_error[0]
        self.assertEqual(
            events,
            [
                {"kind": "point_change", "point": 7, "payload": "first"},
                {"kind": "tick", "point": None, "payload": "second"},
            ],
        )

        sdk.close()
        host_sock.close()

    def test_zero_and_oversize_frame_lengths_are_protocol_errors(self):
        for size in (0, (1 << 20) + 1):
            app_sock, host_sock = socket.socketpair()
            try:
                host_sock.sendall(struct.pack(">I", size))
                with self.assertRaises(SdkError) as ctx:
                    read_frame(app_sock)
                self.assertEqual(ctx.exception.code, "protocol")
            finally:
                app_sock.close()
                host_sock.close()


if __name__ == "__main__":
    unittest.main()
