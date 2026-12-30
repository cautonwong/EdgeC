#!/usr/bin/env python3
"""northbound-698: DL/T 698.45 master-station .eapp sample (ABI v2).

Acts as the 698 master: builds a GET-Request.Normal frame (0x68, length,
ctrl 0x43, server address, CA, HCS, APDU, FCS, 0x16), sends it over a
TCP loopback connection, parses and verifies the GET-Response.Normal
(HCS/FCS, ctrl 0xC3, OAD, A-XDR long-unsigned data), and publishes the
decoded voltage through the host SDK.

CI runs it against a loopback terminal simulator
(catalog/eapp_harness.py); that is explicitly not real hardware and
makes no claim about a real meter/terminal.  Frame layout mirrors
components/dlt698_codec/include/dlt698_codec.h; the sample is self-contained and
does not link platform code.  Peer address comes from
EDGEC_698_HOST / EDGEC_698_PORT and must be allowlisted in
manifest.json capabilities.egress for deployment.
"""

import os
import socket
import struct
import sys

from edge_app_sdk import AppSdk

SERVER_ADDR = bytes([0x01, 0x02, 0x03, 0x04, 0x05, 0x06])
OAD_VOLTAGE = 0x20000200
PIID = 0x01


def fcs16(data):
    """DL/T 698.45 FCS16 (reflected CRC-16, poly 0x8408, init/xor 0xFFFF)."""
    fcs = 0xFFFF
    for byte in data:
        fcs ^= byte
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    return fcs ^ 0xFFFF


def build_frame(ctrl, addr, apdu):
    body = struct.pack("<H", 0) + bytes([ctrl, (len(addr) - 1) & 0x3F])
    body += addr + b"\x10"  # CA (client address)
    total = 1 + len(body) + 2 + len(apdu) + 2 + 1
    body = struct.pack("<H", (total - 2) & 0x3FFF) + body[2:]
    body += struct.pack("<H", fcs16(body)) + apdu  # HCS covers header
    return b"\x68" + body + struct.pack("<H", fcs16(body)) + b"\x16"


def parse_frame(frame):
    if len(frame) < 12 or frame[0] != 0x68 or frame[-1] != 0x16:
        raise ValueError(f"bad 698 frame head/tail: {frame.hex()}")
    length = struct.unpack("<H", frame[1:3])[0] & 0x3FFF
    if length != len(frame) - 2:
        raise ValueError(f"698 length {length} != {len(frame) - 2}")
    addr_len = (frame[4] & 0x3F) + 1
    hcs_off = 5 + addr_len + 1
    if struct.unpack("<H", frame[hcs_off:hcs_off + 2])[0] != fcs16(frame[1:hcs_off]):
        raise ValueError("698 HCS mismatch")
    if struct.unpack("<H", frame[-3:-1])[0] != fcs16(frame[1:-3]):
        raise ValueError("698 FCS mismatch")
    return frame[3], frame[5:5 + addr_len], frame[hcs_off + 2:-3]


def read_voltage(host, port):
    apdu = b"\x05\x01" + bytes([PIID]) + struct.pack(">I", OAD_VOLTAGE) + b"\x00"
    request = build_frame(0x43, SERVER_ADDR, apdu)
    with socket.create_connection((host, port), timeout=10) as peer:
        peer.sendall(request)
        buf = b""
        while len(buf) < 3 or len(buf) < (
                (struct.unpack("<H", buf[1:3])[0] & 0x3FFF) + 2):
            chunk = peer.recv(4096)
            if not chunk:
                raise ConnectionError("698 peer closed early")
            buf += chunk
    ctrl, addr, resp_apdu = parse_frame(buf)
    if ctrl != 0xC3 or addr != SERVER_ADDR:
        raise ValueError(f"698 response ctrl/addr mismatch: {ctrl:#x}")
    # GET-Response.Normal: 85 01 PIID OAD 01 Data 00 00
    if resp_apdu[:2] != b"\x85\x01" or resp_apdu[2] != PIID:
        raise ValueError(f"698 response APDU mismatch: {resp_apdu.hex()}")
    if struct.unpack(">I", resp_apdu[3:7])[0] != OAD_VOLTAGE:
        raise ValueError("698 response OAD mismatch")
    if resp_apdu[7] != 0x01:
        raise ValueError("698 response carries no data (DAR?)")
    data = resp_apdu[8:-2]
    # A-XDR long-unsigned (tag 0x12, 2 bytes BE), voltage in 0.1 V.
    if len(data) != 3 or data[0] != 0x12:
        raise ValueError(f"698 data mismatch: {data.hex()}")
    return struct.unpack(">H", data[1:3])[0] / 10.0


def main():
    fd = 3
    args = sys.argv[1:]
    for i, arg in enumerate(args):
        if arg == "--fd" and i + 1 < len(args):
            fd = int(args[i + 1])
    sdk = AppSdk(socket.socket(fileno=fd))
    if sdk.poll_step(timeout=5.0) <= 0:
        print("northbound-698: hello not received", file=sys.stderr)
        return 1
    handle, _access = sdk.point_resolve("app.northbound-698.value")
    peer_host = os.environ.get("EDGEC_698_HOST", "127.0.0.1")
    peer_port = int(os.environ.get("EDGEC_698_PORT", "6980"))
    voltage = read_voltage(peer_host, peer_port)
    sdk.point_publish(handle, voltage)
    sdk.log("info", f"northbound-698 published {voltage} V from OAD 20000200")
    return 0


if __name__ == "__main__":
    sys.exit(main())
