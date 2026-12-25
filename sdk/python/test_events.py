#!/usr/bin/env python3
"""Focused regression tests for interleaved host events in the Python SDK."""

import os
import selectors
import socket
import struct
import sys
import threading
import time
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

    def test_fileno_selectors_partial_and_poll_step_interop(self):
        app_sock, host_sock = socket.socketpair()
        app_sock.settimeout(2)
        host_sock.settimeout(2)
        sdk = AppSdk(app_sock)
        self.assertEqual(sdk.fileno(), app_sock.fileno())
        events = []
        sdk.set_exports(
            init=lambda: None, on_event=lambda event: events.append(event), stop=lambda: None
        )

        body = (
            b'{"id":101,"fn":"app_on_event",'
            b'"args":{"kind":"point_change","point":7,"payload":"partial"}}'
        )
        wire = struct.pack(">I", len(body)) + body
        for index, byte in enumerate(wire):
            host_sock.sendall(bytes([byte]))
            rc = sdk.poll_step(0)
            if index + 1 < len(wire):
                self.assertEqual(rc, 0)
            else:
                self.assertGreater(rc, 0)
        ack = read_frame(host_sock)
        self.assertEqual(ack["id"], 101)
        self.assertEqual(events, [{"kind": "point_change", "point": 7, "payload": "partial"}])
        self.assertEqual(sdk.poll_step(0), 0)

        selector = selectors.DefaultSelector()
        pipe_r, pipe_w = os.pipe()
        try:
            selector.register(sdk.fileno(), selectors.EVENT_READ, "sdk")
            selector.register(pipe_r, selectors.EVENT_READ, "pipe")
            write_frame(
                host_sock,
                {
                    "id": 102,
                    "fn": "app_on_event",
                    "args": {"kind": "tick", "point": None, "payload": "fd"},
                },
            )
            os.write(pipe_w, b"p")
            ready = selector.select(timeout=1.0)
            tags = sorted(key.data for key, _ in ready)
            self.assertEqual(tags, ["pipe", "sdk"])
            self.assertEqual(os.read(pipe_r, 1), b"p")
            self.assertGreater(sdk.poll_step(0), 0)
        finally:
            selector.close()
            os.close(pipe_r)
            os.close(pipe_w)
        ack = read_frame(host_sock)
        self.assertEqual(ack["id"], 102)
        self.assertEqual(len(events), 2)

        host_error = []

        def fake_host():
            try:
                request = read_frame(host_sock)
                self.assertEqual(request["fn"], "now")
                write_frame(
                    host_sock,
                    {"id": request["id"], "ok": True, "result": {"now_ms": 456}},
                )
            except Exception as exc:
                host_error.append(exc)

        host = threading.Thread(target=fake_host, daemon=True)
        host.start()
        self.assertEqual(sdk.now(), 456)
        host.join(timeout=3)
        self.assertFalse(host.is_alive(), "fake host did not finish")
        if host_error:
            raise host_error[0]
        sdk.close()
        host_sock.close()

    def test_poll_step_eof_and_oversize(self):
        app_sock, host_sock = socket.socketpair()
        sdk = AppSdk(app_sock)
        host_sock.close()
        self.assertEqual(sdk.poll_step(0.1), -1)
        sdk.close()

        for size in (0, (1 << 20) + 1):
            app_sock, host_sock = socket.socketpair()
            sdk = AppSdk(app_sock)
            host_sock.sendall(struct.pack(">I", size))
            self.assertEqual(sdk.poll_step(0.5), -1)
            sdk.close()
            host_sock.close()

    def test_nonblocking_socket_selector_and_call_interop(self):
        app_sock, host_sock = socket.socketpair()
        app_sock.setblocking(False)
        host_sock.settimeout(2)
        sdk = AppSdk(app_sock)
        events = []
        sdk.set_exports(on_event=lambda event: events.append(event))
        selector = selectors.DefaultSelector()
        selector.register(sdk.fileno(), selectors.EVENT_READ)
        try:
            write_frame(
                host_sock,
                {
                    "id": 201,
                    "fn": "app_on_event",
                    "args": {"kind": "nonblock"},
                },
            )
            ready = selector.select(timeout=1.0)
            self.assertTrue(ready)
            self.assertGreaterEqual(sdk.poll_step(0), 1)
            ack = read_frame(host_sock)
            self.assertEqual(ack["id"], 201)
            self.assertEqual(events, [{"kind": "nonblock"}])
            self.assertEqual(app_sock.gettimeout(), 0.0)

            host_error = []

            def fake_host():
                try:
                    request = read_frame(host_sock)
                    self.assertEqual(request["fn"], "now")
                    time.sleep(0.05)
                    write_frame(
                        host_sock,
                        {"id": request["id"], "ok": True, "result": {"now_ms": 789}},
                    )
                except Exception as exc:
                    host_error.append(exc)

            host = threading.Thread(target=fake_host, daemon=True)
            host.start()
            self.assertEqual(sdk.now(), 789)
            host.join(timeout=3)
            self.assertFalse(host.is_alive(), "fake host did not finish")
            if host_error:
                raise host_error[0]
        finally:
            selector.close()
            sdk.close()
            host_sock.close()

    def test_poll_step_propagates_callback_exception_and_default_init_stop(self):
        app_sock, host_sock = socket.socketpair()
        host_sock.settimeout(2)
        sdk = AppSdk(app_sock)
        # Without set_exports, init/stop still return a clean ok response.
        self.assertEqual(sdk.dispatch({"id": 5, "fn": "app_init", "args": {}}),
                         {"id": 5, "ok": True, "result": {}})
        self.assertEqual(sdk.dispatch({"id": 6, "fn": "app_stop", "args": {}}),
                         {"id": 6, "ok": True, "result": {}})

        def boom(event):
            raise RuntimeError("handler boom")

        sdk.set_exports(on_event=boom)
        write_frame(host_sock, {"id": 301, "fn": "app_on_event", "args": {}})
        with self.assertRaises(RuntimeError):
            sdk.poll_step(0)
        # poll_step must restore the original blocking mode even on exception.
        self.assertIsNone(app_sock.gettimeout())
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
