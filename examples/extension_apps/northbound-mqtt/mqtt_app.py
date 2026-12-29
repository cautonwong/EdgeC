#!/usr/bin/env python3
"""northbound-mqtt: MQTT northbound .eapp sample (ABI v2).

Reads its point through the host SDK, then publishes the value to an
MQTT broker (CONNECT -> PUBLISH QoS0 -> PINGREQ -> DISCONNECT, MQTT
3.1.1, hand-rolled so the sample has no third-party dependency).

CI runs it against a loopback fake broker (catalog/eapp_harness.py);
that is explicitly not a real broker.  In deployment the broker host
must be declared in manifest.json capabilities.egress and provided via
EDGEC_MQTT_HOST / EDGEC_MQTT_PORT.
"""

import json
import os
import socket
import struct
import sys

from edge_app_sdk import AppSdk

CLIENT_ID = "edgec-northbound-mqtt"
TOPIC = "edgec/northbound/telemetry"


def _mqtt_string(text):
    raw = text.encode("utf-8")
    return struct.pack(">H", len(raw)) + raw


def _mqtt_packet(first_byte, body):
    remaining = len(body)
    encoded = bytearray()
    while True:
        digit = remaining % 128
        remaining //= 128
        if remaining:
            digit |= 0x80
        encoded.append(digit)
        if not remaining:
            break
    return bytes([first_byte]) + bytes(encoded) + body


def _read_exact(sock, size):
    chunks = []
    while size:
        chunk = sock.recv(size)
        if not chunk:
            raise ConnectionError("broker closed the connection")
        chunks.append(chunk)
        size -= len(chunk)
    return b"".join(chunks)


def _read_packet(sock):
    first = _read_exact(sock, 1)[0]
    multiplier = 1
    remaining = 0
    while True:
        digit = _read_exact(sock, 1)[0]
        remaining += (digit & 0x7F) * multiplier
        multiplier *= 128
        if not digit & 0x80:
            break
    body = _read_exact(sock, remaining) if remaining else b""
    return first, body


def publish_telemetry(host, port, value):
    with socket.create_connection((host, port), timeout=10) as broker:
        connect_body = (
            _mqtt_string("MQTT") + bytes([4, 0x02])
            + struct.pack(">H", 60) + _mqtt_string(CLIENT_ID))
        broker.sendall(_mqtt_packet(0x10, connect_body))
        first, body = _read_packet(broker)
        if first >> 4 != 2 or body != b"\x00\x00":
            raise ConnectionError(f"CONNACK rejected: {first:#x} {body.hex()}")
        payload = json.dumps(
            {"point": "app.northbound-mqtt.value", "value": value,
             "quality": "good"},
            separators=(",", ":")).encode("utf-8")
        broker.sendall(_mqtt_packet(0x30, _mqtt_string(TOPIC) + payload))
        broker.sendall(_mqtt_packet(0xC0, b""))  # PINGREQ
        first, _ = _read_packet(broker)
        if first >> 4 != 13:
            raise ConnectionError(f"expected PINGRESP, got type {first >> 4}")
        broker.sendall(_mqtt_packet(0xE0, b""))  # DISCONNECT


def main():
    fd = 3
    args = sys.argv[1:]
    for i, arg in enumerate(args):
        if arg == "--fd" and i + 1 < len(args):
            fd = int(args[i + 1])
    sdk = AppSdk(socket.socket(fileno=fd))
    if sdk.poll_step(timeout=5.0) <= 0:
        print("northbound-mqtt: hello not received", file=sys.stderr)
        return 1
    handle, _access = sdk.point_resolve("app.northbound-mqtt.value")
    value, quality, _ts = sdk.point_read(handle)
    if quality != "good":
        print(f"northbound-mqtt: quality {quality!r}", file=sys.stderr)
        return 1
    broker_host = os.environ.get("EDGEC_MQTT_HOST", "127.0.0.1")
    broker_port = int(os.environ.get("EDGEC_MQTT_PORT", "1883"))
    publish_telemetry(broker_host, broker_port, value)
    sdk.log("info", f"northbound-mqtt published {value} to {TOPIC}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
