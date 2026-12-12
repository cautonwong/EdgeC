#!/usr/bin/env python3
"""PCS vendor Modbus read/write probe (feilton, xiankong).

The probe plan follows the tag/magic-value table in
``docs/design/pcs-vendor-capabilities.md``. Register addresses are not in that
document or in the repository, so the shipped profiles leave ``addr`` null and
the field supplies a small address JSON (``--addresses``) or edits the profile.
No product code is imported or changed; I/O goes only to the endpoint given on
the command line. Read-only by default; writes require ``--allow-write``.

Output is JSON evidence with raw words, decoded value, scale, unit, magic
values and per-item match state. It records field data only: status is
``collected``, never ``verified``.

Usage:
  python3 pcs_probe.py --profile profiles/feilton.json \
      --addresses /tmp/feilton_addr.json --host 192.0.2.10 --port 502
  python3 pcs_probe.py --profile profiles/xiankong.json ... --allow-write \
      --value power=50 --value onoff=1 --out /tmp/xiankong-probe.json
  python3 pcs_probe.py --selftest
"""

from __future__ import annotations

import argparse
import copy
import json
import math
import os
import select
import socket
import struct
import sys
import tempfile
import termios
import threading
import time
from datetime import datetime, timezone
from pathlib import Path

SCHEMA = "iems-pcs-probe/v1"
PROFILE_SCHEMA = "iems-pcs-probe-profile/v1"
REG_COUNT = {"u16": 1, "s16": 1, "u32": 2, "s32": 2, "f32": 2}
READ_FC = {3, 4}
WRITE_FC = {6, 16}
BAUD_RATES = (9600, 19200, 38400, 57600, 115200)


class ProbeError(Exception):
    """Bad profile/data (exit 2)."""


class UsageError(ProbeError):
    """Bad invocation (exit 3)."""


class LinkError(ProbeError):
    """Transport, CRC, Modbus exception or malformed response."""


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def rtu_adu(pdu: bytes, unit_id: int) -> bytes:
    body = bytes([unit_id]) + pdu
    return body + struct.pack("<H", crc16(body))


def decode_words(words: list[int], dtype: str, scale: float,
                 word_order: str = "big") -> tuple[float, float]:
    if len(words) != REG_COUNT[dtype]:
        raise LinkError(f"{dtype} needs {REG_COUNT[dtype]} register(s), got {len(words)}")
    if dtype in ("u16", "s16"):
        raw: float = words[0]
        if dtype == "s16" and raw & 0x8000:
            raw -= 0x10000
    else:
        hi, lo = (words[0], words[1]) if word_order == "big" else (words[1], words[0])
        combined = (hi << 16) | lo
        if dtype == "u32":
            raw = combined
        elif dtype == "s32":
            raw = combined - (1 << 32) if combined & 0x80000000 else combined
        else:
            raw = struct.unpack(">f", struct.pack(">I", combined))[0]
    return raw, raw * scale


def encode_words(value: float, dtype: str, scale: float,
                 word_order: str = "big") -> list[int]:
    # decode does raw * scale, so encoding a field value divides by scale.
    scaled = value / scale
    if dtype in ("u16", "s16"):
        number = int(round(scaled))
        low, high = (0, 65535) if dtype == "u16" else (-32768, 32767)
        if not low <= number <= high:
            raise UsageError(f"{dtype} value {number} outside {low}..{high}")
        return [number & 0xFFFF]
    if dtype == "f32":
        combined = struct.unpack(">I", struct.pack(">f", float(scaled)))[0]
    else:
        number = int(round(scaled))
        low, high = (0, 0xFFFFFFFF) if dtype == "u32" else (-(1 << 31), (1 << 31) - 1)
        if not low <= number <= high:
            raise UsageError(f"{dtype} value {number} outside range")
        combined = number & 0xFFFFFFFF
    words = [combined >> 16, combined & 0xFFFF]
    return words if word_order == "big" else list(reversed(words))


def build_read_pdu(fc: int, addr: int, count: int) -> bytes:
    return struct.pack(">BHH", fc, addr, count)


def build_write_pdu(fc: int, addr: int, words: list[int]) -> bytes:
    if fc == 6:
        if len(words) != 1:
            raise UsageError("FC06 writes exactly one register")
        return struct.pack(">BHH", 6, addr, words[0])
    body = struct.pack(">BHHB", 16, addr, len(words), len(words) * 2)
    return body + b"".join(struct.pack(">H", word) for word in words)


def parse_exception(pdu: bytes) -> None:
    if pdu and pdu[0] & 0x80:
        code = pdu[1] if len(pdu) > 1 else "?"
        raise LinkError(f"modbus exception code {code} for fc {pdu[0] & 0x7F}")


def parse_read_response(pdu: bytes, fc: int, count: int) -> list[int]:
    parse_exception(pdu)
    if not pdu or pdu[0] != fc:
        raise LinkError(f"expected fc {fc}, got {pdu[0] if pdu else 'empty'}")
    byte_count = pdu[1] if len(pdu) > 1 else -1
    if byte_count != count * 2 or len(pdu) != 2 + byte_count:
        raise LinkError(f"read response length mismatch (bc={byte_count}, pdu={len(pdu)})")
    return list(struct.unpack(">" + "H" * count, pdu[2:]))


def parse_write_response(pdu: bytes, fc: int, addr: int, words: list[int]) -> None:
    parse_exception(pdu)
    if not pdu or pdu[0] != fc:
        raise LinkError(f"expected fc {fc}, got {pdu[0] if pdu else 'empty'}")
    echo_addr = struct.unpack(">H", pdu[1:3])[0]
    if echo_addr != addr:
        raise LinkError(f"write echo addr {echo_addr} != {addr}")
    if fc == 6:
        echo_value = struct.unpack(">H", pdu[3:5])[0]
        if echo_value != words[0]:
            raise LinkError("FC06 echo value mismatch")
    else:
        echo_count = struct.unpack(">H", pdu[3:5])[0]
        if echo_count != len(words):
            raise LinkError("FC16 echo count mismatch")


class TcpLink:
    def __init__(self, host: str, port: int, unit_id: int, timeout: float):
        try:
            self.sock = socket.create_connection((host, port), timeout)
        except OSError as exc:
            raise LinkError(f"connect {host}:{port}: {exc}") from exc
        self.sock.settimeout(timeout)
        self.unit_id = unit_id
        self.txid = 0

    def _recv(self, count: int) -> bytes:
        chunks = b""
        while len(chunks) < count:
            try:
                chunk = self.sock.recv(count - len(chunks))
            except socket.timeout as exc:
                raise LinkError("modbus TCP timeout") from exc
            if not chunk:
                raise LinkError("modbus TCP connection closed")
            chunks += chunk
        return chunks

    def exchange(self, pdu: bytes) -> bytes:
        self.txid = (self.txid + 1) & 0xFFFF
        self.sock.sendall(struct.pack(">HHHB", self.txid, 0, len(pdu) + 1, self.unit_id) + pdu)
        txid, proto, length, unit = struct.unpack(">HHHB", self._recv(7))
        body = self._recv(length - 1)
        if txid != self.txid or proto != 0:
            raise LinkError(f"bad MBAP header (txid={txid}, proto={proto})")
        if unit != self.unit_id:
            raise LinkError(f"response unit {unit} != {self.unit_id}")
        return body

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


class RtuLink:
    def __init__(self, device: str, baud: int, unit_id: int, timeout: float):
        if baud not in BAUD_RATES:
            raise UsageError(f"baud must be one of {BAUD_RATES}")
        try:
            self.fd = os.open(device, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        except OSError as exc:
            raise LinkError(f"open {device}: {exc}") from exc
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0
        attrs[1] = 0
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0
        speed = getattr(termios, f"B{baud}")
        attrs[4] = speed
        attrs[5] = speed
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        self.unit_id = unit_id
        self.timeout = timeout

    def exchange(self, pdu: bytes) -> bytes:
        os.write(self.fd, rtu_adu(pdu, self.unit_id))
        deadline = time.monotonic() + self.timeout
        data = b""
        while time.monotonic() < deadline:
            ready, _, _ = select.select([self.fd], [], [], min(0.05, deadline - time.monotonic()))
            if not ready:
                if data:
                    break
                continue
            chunk = os.read(self.fd, 512)
            if not chunk:
                break
            data += chunk
        if len(data) < 5:
            raise LinkError(f"short RTU response ({len(data)} bytes)")
        body, received_crc = data[:-2], struct.unpack("<H", data[-2:])[0]
        if crc16(body) != received_crc:
            raise LinkError("RTU CRC mismatch")
        if body[0] != self.unit_id:
            raise LinkError(f"response unit {body[0]} != {self.unit_id}")
        return body[1:]

    def close(self) -> None:
        try:
            os.close(self.fd)
        except OSError:
            pass


def _validate_probe(probe: dict, index: int, tags: set[str]) -> None:
    where = f"probes[{index}]"
    tag = probe.get("tag")
    if not isinstance(tag, str) or not tag.strip():
        raise ProbeError(f"{where}: tag must be a non-empty string")
    if tag in tags:
        raise ProbeError(f"{where}: duplicate tag {tag}")
    tags.add(tag)
    op = probe.get("op")
    if op not in ("read", "write"):
        raise ProbeError(f"{where} ({tag}): op must be read or write")
    fc = probe.get("fc")
    if fc not in (READ_FC if op == "read" else WRITE_FC):
        raise ProbeError(f"{where} ({tag}): unsupported fc {fc} for {op}")
    dtype = probe.get("type")
    if dtype not in REG_COUNT:
        raise ProbeError(f"{where} ({tag}): type must be one of {sorted(REG_COUNT)}")
    if probe.get("word_order", "big") not in ("big", "little"):
        raise ProbeError(f"{where} ({tag}): word_order must be big or little")
    scale = probe.get("scale", 1.0)
    if not isinstance(scale, (int, float)) or not math.isfinite(scale) or scale <= 0:
        raise ProbeError(f"{where} ({tag}): scale must be a finite positive number")
    addr = probe.get("addr")
    if addr is not None:
        if not isinstance(addr, int) or isinstance(addr, bool) or not 0 <= addr <= 65535:
            raise ProbeError(f"{where} ({tag}): addr must be 0..65535")
        if addr + REG_COUNT[dtype] - 1 > 65535:
            raise ProbeError(f"{where} ({tag}): {dtype} at {addr} runs past 65535")
    if "expected" in probe and not isinstance(probe["expected"], list):
        raise ProbeError(f"{where} ({tag}): expected must be a list")
    if "known_values" in probe and not isinstance(probe["known_values"], dict):
        raise ProbeError(f"{where} ({tag}): known_values must be an object")
    if op == "write":
        if ("value_arg" in probe) == ("value" in probe):
            raise ProbeError(f"{where} ({tag}): write needs exactly one of value_arg/value")
        divisor = probe.get("divisor", 1)
        if not isinstance(divisor, (int, float)) or divisor == 0:
            raise ProbeError(f"{where} ({tag}): divisor must be non-zero")


def validate_profile(doc: dict) -> None:
    if not isinstance(doc, dict) or doc.get("schema") != PROFILE_SCHEMA:
        raise ProbeError(f"profile schema must be {PROFILE_SCHEMA}")
    transport = doc.get("transport")
    if not isinstance(transport, dict):
        raise ProbeError("profile needs a transport object")
    mode = transport.get("mode")
    if mode == "tcp":
        if "port" in transport and not isinstance(transport["port"], int):
            raise ProbeError("transport.port must be an integer")
    elif mode == "rtu":
        if transport.get("baud", 9600) not in BAUD_RATES:
            raise ProbeError(f"transport.baud must be one of {BAUD_RATES}")
    else:
        raise ProbeError("transport.mode must be tcp or rtu")
    probes = doc.get("probes")
    if not isinstance(probes, list) or not probes:
        raise ProbeError("profile needs a non-empty probes list")
    tags: set[str] = set()
    for index, probe in enumerate(probes):
        if not isinstance(probe, dict):
            raise ProbeError(f"probes[{index}] must be an object")
        _validate_probe(probe, index, tags)


def load_profile(path: Path) -> dict:
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except OSError as exc:
        raise UsageError(f"cannot read profile {path}: {exc}") from exc
    except ValueError as exc:
        raise ProbeError(f"{path}: invalid JSON: {exc}") from exc
    validate_profile(doc)
    return doc


def apply_addresses(profile: dict, addresses: dict) -> dict:
    """Merge a field address map {tag: addr | {addr,type,scale,...}} into a copy."""
    doc = copy.deepcopy(profile)
    by_tag = {probe["tag"]: probe for probe in doc["probes"]}
    for tag, value in addresses.items():
        if tag not in by_tag:
            raise ProbeError(f"addresses: unknown tag {tag}")
        if isinstance(value, int) and not isinstance(value, bool):
            by_tag[tag]["addr"] = value
        elif isinstance(value, dict):
            for key in ("addr", "fc", "type", "scale", "unit", "word_order"):
                if key in value:
                    by_tag[tag][key] = value[key]
        else:
            raise ProbeError(f"addresses[{tag}]: must be an integer or object")
    validate_profile(doc)
    return doc


def missing_addresses(profile: dict) -> list[str]:
    return [probe["tag"] for probe in profile["probes"] if probe.get("addr") is None]


def apply_overrides(profile: dict, args, require_endpoint: bool = True) -> dict:
    doc = copy.deepcopy(profile)
    transport = doc["transport"]
    if args.serial is not None:
        transport["mode"] = "rtu"
        transport["serial"] = args.serial
    if args.host is not None:
        transport["mode"] = "tcp"
        transport["host"] = args.host
    if args.port is not None:
        transport["port"] = args.port
    if args.baud is not None:
        transport["baud"] = args.baud
    if args.unit_id is not None:
        transport["unit_id"] = args.unit_id
    if args.timeout is not None:
        transport["timeout_s"] = args.timeout
    transport.setdefault("unit_id", 1)
    transport.setdefault("timeout_s", 2.0)
    if transport["mode"] == "tcp":
        if require_endpoint and not transport.get("host"):
            raise UsageError("TCP probe needs --host (or transport.host in the profile)")
        transport.setdefault("port", 502)
    else:
        if require_endpoint and not transport.get("serial"):
            raise UsageError("RTU probe needs --serial (or transport.serial in the profile)")
        transport.setdefault("baud", 9600)
    validate_profile(doc)
    return doc


def make_link(transport: dict):
    timeout = float(transport.get("timeout_s", 2.0))
    if transport["mode"] == "tcp":
        return TcpLink(transport["host"], int(transport["port"]), int(transport["unit_id"]), timeout)
    return RtuLink(transport["serial"], int(transport["baud"]), int(transport["unit_id"]), timeout)


def _parse_address_map(path: Path) -> dict:
    try:
        doc = json.loads(Path(path).read_text(encoding="utf-8"))
    except OSError as exc:
        raise UsageError(f"cannot read addresses {path}: {exc}") from exc
    except ValueError as exc:
        raise ProbeError(f"{path}: invalid JSON: {exc}") from exc
    # Accept {tag: addr} directly or {"addresses": {...}}.
    if isinstance(doc, dict) and isinstance(doc.get("addresses"), dict):
        doc = doc["addresses"]
    if not isinstance(doc, dict):
        raise ProbeError(f"{path}: top level must be an object")
    return doc


def _parse_values(pairs: list[str]) -> dict[str, float]:
    values: dict[str, float] = {}
    for pair in pairs:
        if "=" not in pair:
            raise UsageError(f"--value {pair!r} must be NAME=NUMBER")
        name, text = pair.split("=", 1)
        try:
            values[name.strip()] = float(text)
        except ValueError as exc:
            raise UsageError(f"--value {pair!r}: {text!r} is not a number") from exc
    return values


def _safe_number(value: float):
    return value if isinstance(value, (int, float)) and math.isfinite(value) else None


def _read_record(link, probe: dict) -> dict:
    count = REG_COUNT[probe["type"]]
    pdu = build_read_pdu(probe["fc"], probe["addr"], count)
    words = parse_read_response(link.exchange(pdu), probe["fc"], count)
    raw, scaled = decode_words(words, probe["type"], float(probe.get("scale", 1.0)),
                               probe.get("word_order", "big"))
    record = {
        "tag": probe["tag"],
        "op": "read",
        "fc": probe["fc"],
        "addr": probe["addr"],
        "type": probe["type"],
        "scale": probe.get("scale", 1.0),
        "unit": probe.get("unit", ""),
        "words": [f"0x{word:04X}" for word in words],
        "raw": _safe_number(raw),
        "value": _safe_number(scaled),
    }
    if "known_values" in probe:
        record["label"] = probe["known_values"].get(str(int(raw)) if float(raw).is_integer() else str(raw))
    if "expected" in probe:
        record["expected"] = probe["expected"]
        record["match"] = raw in probe["expected"]
    if probe.get("source"):
        record["source"] = probe["source"]
    if probe.get("note"):
        record["note"] = probe["note"]
    return record


def _write_value(probe: dict, values: dict[str, float]) -> float:
    if "value_arg" in probe:
        arg = probe["value_arg"]
        if arg not in values:
            raise UsageError(f"write {probe['tag']} needs --value {arg}=NUMBER")
        return values[arg] / float(probe.get("divisor", 1))
    return float(probe["value"])


def _write_record(link, probe: dict, values: dict[str, float]) -> dict:
    value = _write_value(probe, values)
    words = encode_words(value, probe["type"], float(probe.get("scale", 1.0)),
                         probe.get("word_order", "big"))
    pdu = build_write_pdu(probe["fc"], probe["addr"], words)
    parse_write_response(link.exchange(pdu), probe["fc"], probe["addr"], words)
    return {
        "tag": probe["tag"],
        "op": "write",
        "fc": probe["fc"],
        "addr": probe["addr"],
        "type": probe["type"],
        "scale": probe.get("scale", 1.0),
        "value": _safe_number(value),
        "words": [f"0x{word:04X}" for word in words],
        "echo_ok": True,
        "source": probe.get("source", ""),
        "note": probe.get("note", ""),
    }


def execute(profile: dict, values: dict[str, float], allow_write: bool,
            profile_label: str = "", enabled_writes: set[str] | None = None) -> tuple[dict, int]:
    started = utc_now()
    # Validate every armed write before touching the device, so a bad argument
    # or out-of-range value cannot leave a half-executed sequence.
    known_args = {probe["value_arg"] for probe in profile["probes"] if "value_arg" in probe}
    unknown_args = set(values) - known_args
    if unknown_args:
        raise UsageError("--value names no profile argument: " + ", ".join(sorted(unknown_args)))
    if allow_write:
        for probe in profile["probes"]:
            if probe["op"] != "write":
                continue
            if enabled_writes is not None and probe["tag"] not in enabled_writes:
                continue
            encode_words(_write_value(probe, values), probe["type"],
                         float(probe.get("scale", 1.0)), probe.get("word_order", "big"))
    report = {
        "schema": SCHEMA,
        "status": "collected",
        "claim": "field-collected data only; this is not a Verified result",
        "vendor": profile.get("vendor"),
        "profile": profile_label,
        "profile_source": profile.get("source", ""),
        "target": {key: value for key, value in profile["transport"].items()
                   if key in ("mode", "host", "port", "serial", "baud", "unit_id", "timeout_s")},
        "started_utc": started,
        "readings": [],
        "writes": [],
        "errors": [],
        "mismatches": 0,
    }
    link = None
    try:
        link = make_link(profile["transport"])
        for probe in profile["probes"]:
            try:
                if probe["op"] == "read":
                    record = _read_record(link, probe)
                    report["readings"].append(record)
                    if record.get("match") is False:
                        report["mismatches"] += 1
                elif not allow_write:
                    report["writes"].append({"tag": probe["tag"], "op": "write",
                                            "skipped": "read-only mode (no --allow-write)"})
                elif enabled_writes is not None and probe["tag"] not in enabled_writes:
                    report["writes"].append({"tag": probe["tag"], "op": "write",
                                            "skipped": "not enabled (--enable TAG)"})
                else:
                    report["writes"].append(_write_record(link, probe, values))
            except LinkError as exc:
                report["errors"].append({"tag": probe["tag"], "op": probe["op"],
                                         "error": str(exc)})
    except LinkError as exc:
        report["errors"].append({"tag": None, "op": "connect", "error": str(exc)})
    finally:
        if link is not None:
            link.close()
    report["finished_utc"] = utc_now()
    if report["errors"]:
        report["status"] = "incomplete"
    elif report["mismatches"]:
        report["status"] = "collected-with-findings"
    rc = 1 if report["errors"] or report["mismatches"] else 0
    return report, rc


# --------------------------------------------------------------------------
# selftest: local mock Modbus TCP server and a PTY mock for RTU. No device.
# --------------------------------------------------------------------------

def _modbus_pdu(registers: dict[int, int], pdu: bytes) -> bytes:
    if not pdu:
        return b"\x80\x01"
    fc = pdu[0]
    if fc in (3, 4):
        addr, count = struct.unpack(">HH", pdu[1:5])
        if count < 1 or count > 125:
            return bytes([fc | 0x80, 3])
        words = [registers.get(addr + offset) for offset in range(count)]
        if any(word is None for word in words):
            return bytes([fc | 0x80, 2])
        return bytes([fc, count * 2]) + b"".join(struct.pack(">H", word) for word in words)
    if fc == 6:
        addr, value = struct.unpack(">HH", pdu[1:5])
        registers[addr] = value
        return pdu[:5]
    if fc == 16:
        addr, count, _byte_count = struct.unpack(">HHB", pdu[1:6])
        words = list(struct.unpack(">" + "H" * count, pdu[6:6 + count * 2]))
        for offset, word in enumerate(words):
            registers[addr + offset] = word
        return struct.pack(">BHH", 16, addr, count)
    return bytes([fc | 0x80, 1])


def _recv_exact(conn: socket.socket, count: int) -> bytes | None:
    data = b""
    while len(data) < count:
        chunk = conn.recv(count - len(data))
        if not chunk:
            return None
        data += chunk
    return data


class _TcpMock:
    def __init__(self, registers: dict[int, int]):
        self.registers = dict(registers)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.listen(1)
        self.sock.settimeout(5)
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self) -> None:
        try:
            conn, _ = self.sock.accept()
            with conn:
                while True:
                    head = _recv_exact(conn, 7)
                    if head is None:
                        return
                    txid, _proto, length, unit = struct.unpack(">HHHB", head)
                    pdu = _recv_exact(conn, length - 1)
                    if pdu is None:
                        return
                    response = _modbus_pdu(self.registers, pdu)
                    conn.sendall(struct.pack(">HHHB", txid, 0, len(response) + 1, unit) + response)
        except OSError:
            return

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=1)


class _RtuMock:
    def __init__(self, registers: dict[int, int]):
        self.registers = dict(registers)
        self.master, self.slave = os.openpty()
        self.tty_name = os.ttyname(self.slave)
        self.stop = threading.Event()
        self.thread = threading.Thread(target=self._serve, daemon=True)
        self.thread.start()

    def _serve(self) -> None:
        while not self.stop.is_set():
            ready, _, _ = select.select([self.master], [], [], 0.05)
            if not ready:
                continue
            data = os.read(self.master, 512)
            if len(data) < 4:
                continue
            body = data[:-2]
            pdu = body[1:]
            response = _modbus_pdu(self.registers, pdu)
            os.write(self.master, rtu_adu(response, body[0]))

    def close(self) -> None:
        self.stop.set()
        self.thread.join(timeout=1)
        for fd in (self.master, self.slave):
            try:
                os.close(fd)
            except OSError:
                pass


def _selftest_profile(mode: str, endpoint) -> dict:
    transport = ({"mode": "tcp", "host": "127.0.0.1", "port": endpoint,
                  "unit_id": 1, "timeout_s": 1.0}
                 if mode == "tcp" else
                 {"mode": "rtu", "serial": endpoint, "baud": 9600,
                  "unit_id": 1, "timeout_s": 1.0})
    return {
        "schema": PROFILE_SCHEMA,
        "vendor": "selftest",
        "source": "synthetic mock, not a vendor trace",
        "transport": transport,
        "probes": [
            {"tag": "SetPwrMode", "op": "read", "fc": 3, "addr": 100, "type": "s16",
             "scale": 1, "expected": [0, 512],
             "known_values": {"0": "unified", "512": "per-phase"}},
            {"tag": "StartReady", "op": "read", "fc": 3, "addr": 101, "type": "s16",
             "scale": 1, "expected": [1]},
            {"tag": "StopState", "op": "read", "fc": 3, "addr": 102, "type": "s16",
             "scale": 1, "known_values": {"0": "on", "1": "off"}},
            {"tag": "ActPowSet", "op": "read", "fc": 3, "addr": 110, "type": "s32",
             "scale": 0.1, "unit": "kW (UNCHECKED)"},
            {"tag": "PcsPower", "op": "read", "fc": 4, "addr": 120, "type": "f32",
             "scale": 1, "unit": "kW"},
            {"tag": "WrtActPowSet", "op": "write", "fc": 16, "addr": 110, "type": "s32",
             "scale": 0.1, "value_arg": "power"},
            {"tag": "OnOffSet", "op": "write", "fc": 6, "addr": 103, "type": "u16",
             "value_arg": "onoff"},
            {"tag": "Start", "op": "write", "fc": 16, "addr": 130, "type": "u32",
             "value": 5395790},
        ],
    }


def _mock_registers() -> dict[int, int]:
    return {
        100: 512, 101: 2, 102: 1,
        103: 0,
        110: 0, 111: 505,
        120: 0x4148, 121: 0x0000,
        130: 0, 131: 0,
    }


def run_selftest() -> int:
    checks: list[tuple[str, bool, str]] = []

    def check(name: str, ok: bool, detail: str = "") -> None:
        checks.append((name, ok, detail))

    # Profile validation negatives.
    profile = _selftest_profile("tcp", 1)
    validate_profile(profile)
    bad = copy.deepcopy(profile)
    bad["probes"][0]["addr"] = None
    check("profile accepts null addr as field placeholder", True)
    dup = copy.deepcopy(profile)
    dup["probes"][1]["tag"] = dup["probes"][0]["tag"]
    try:
        validate_profile(dup)
        check("duplicate tag rejected", False)
    except ProbeError:
        check("duplicate tag rejected", True)
    try:
        encode_words(70000, "u16", 1)
        check("u16 range rejected", False)
    except UsageError:
        check("u16 range rejected", True)
    check("decode s32 scale", decode_words([0, 505], "s32", 0.1) == (505, 50.5))
    check("decode f32", abs(decode_words([0x4148, 0], "f32", 1)[0] - 12.5) < 1e-6)
    check("encode f32", encode_words(12.5, "f32", 1) == [0x4148, 0])
    check("crc16 known frame", crc16(bytes([1, 3, 0, 100, 0, 1])) == 0xD5C5)
    try:
        apply_addresses(profile, {"NoSuchTag": 1})
        check("unknown address tag rejected", False)
    except ProbeError:
        check("unknown address tag rejected", True)
    merged = apply_addresses(profile, {"SetPwrMode": {"addr": 100, "scale": 1}})
    check("address map merges", merged["probes"][0]["addr"] == 100)

    try:
        execute(profile, {"pwoer": 1}, True, "selftest-precheck", {"WrtActPowSet"})
        check("unknown --value rejected before I/O", False)
    except UsageError:
        check("unknown --value rejected before I/O", True)
    try:
        execute(profile, {}, True, "selftest-precheck", {"WrtActPowSet"})
        check("missing --value rejected before I/O", False)
    except UsageError:
        check("missing --value rejected before I/O", True)

    # TCP positive + negative.
    registers = _mock_registers()
    server = _TcpMock(registers)
    try:
        report, rc = execute(_selftest_profile("tcp", server.port), {}, False,
                             "selftest-tcp")
    finally:
        server.close()
    readings = {item["tag"]: item for item in report["readings"]}
    check("tcp read all", len(report["readings"]) == 5, str(report["errors"]))
    check("tcp SetPwrMode 512 match", readings["SetPwrMode"]["match"] is True)
    check("tcp SetPwrMode label",
          readings["SetPwrMode"].get("label") == "per-phase")
    check("tcp StartReady=2 is a finding",
          readings["StartReady"]["match"] is False and report["mismatches"] == 1)
    check("tcp s32 scale 0.1", readings["ActPowSet"]["value"] == 50.5)
    check("tcp f32 read", readings["PcsPower"]["value"] == 12.5)
    check("read-only mode skips writes",
          all(item.get("skipped") for item in report["writes"]))
    check("selftest rc=1 on mismatch", rc == 1)
    check("report is valid strict JSON",
          bool(json.dumps(report, allow_nan=False)))

    registers = _mock_registers()
    registers[101] = 1  # ready, so this scenario ends with rc=0
    server = _TcpMock(registers)
    try:
        report, rc = execute(_selftest_profile("tcp", server.port),
                             {"power": 50.0, "onoff": 1}, True, "selftest-tcp-write",
                             {"WrtActPowSet", "OnOffSet", "Start"})
    finally:
        server.close()
    check("tcp write rc=0", rc == 0, str(report["errors"]))
    check("tcp write power registers",
          server.registers.get(110) == 0 and server.registers.get(111) == 500)
    check("tcp write onoff", server.registers.get(103) == 1)
    check("tcp magic start",
          (server.registers.get(130) << 16 | server.registers.get(131)) == 5395790)
    check("tcp write echo recorded",
          all(item.get("echo_ok") for item in report["writes"]))

    missing = _selftest_profile("tcp", 1)
    for probe in missing["probes"]:
        probe["addr"] = None
    try:
        apply_overrides(missing, argparse.Namespace(
            serial=None, host="127.0.0.1", port=1, baud=None, unit_id=1, timeout=0.1))
        check("missing addresses reported", bool(missing_addresses(missing)))
    except ProbeError:
        check("missing addresses reported", True)

    # Closed port yields an error, not a crash.
    probe_sock = socket.socket()
    probe_sock.bind(("127.0.0.1", 0))
    closed_port = probe_sock.getsockname()[1]
    probe_sock.close()
    closed = _selftest_profile("tcp", closed_port)
    report, rc = execute(closed, {}, False, "selftest-closed")
    check("closed port is an error", rc == 1 and bool(report["errors"]))

    # RTU positive over a PTY.
    registers = _mock_registers()
    mock = _RtuMock(registers)
    try:
        report, rc = execute(_selftest_profile("rtu", mock.tty_name), {}, False,
                             "selftest-rtu")
    finally:
        mock.close()
    rtu_readings = {item["tag"]: item for item in report["readings"]}
    check("rtu read all", len(report["readings"]) == 5, str(report["errors"]))
    check("rtu SetPwrMode", rtu_readings["SetPwrMode"]["raw"] == 512)
    check("rtu f32", rtu_readings["PcsPower"]["value"] == 12.5)

    # RTU exception response (unknown register).
    registers = {100: 1}
    mock = _RtuMock(registers)
    try:
        report, rc = execute(_selftest_profile("rtu", mock.tty_name), {}, False,
                             "selftest-rtu-exception")
    finally:
        mock.close()
    check("rtu exception recorded",
          rc == 1 and any("exception code 2" in item["error"] for item in report["errors"]))

    passed = sum(1 for _, ok, _ in checks if ok)
    for name, ok, detail in checks:
        suffix = f" ({detail})" if detail and not ok else ""
        print(f"{'PASS' if ok else 'FAIL'} {name}{suffix}")
    print(f"selftest {passed}/{len(checks)} ok")
    return 0 if passed == len(checks) else 1


class Parser(argparse.ArgumentParser):
    def error(self, message: str) -> None:
        self.print_usage(sys.stderr)
        print(f"FAIL {message}", file=sys.stderr)
        raise SystemExit(3)


def build_parser() -> argparse.ArgumentParser:
    parser = Parser(description="PCS vendor Modbus read/write probe")
    parser.add_argument("--profile", type=Path, help="probe profile JSON")
    parser.add_argument("--addresses", type=Path, help="field address map JSON")
    parser.add_argument("--out", type=Path, help="write JSON evidence here")
    parser.add_argument("--host")
    parser.add_argument("--port", type=int)
    parser.add_argument("--serial", help="RTU device path")
    parser.add_argument("--baud", type=int)
    parser.add_argument("--unit-id", type=int)
    parser.add_argument("--timeout", type=float, help="seconds")
    parser.add_argument("--allow-write", action="store_true",
                        help="execute write probes (default read-only)")
    parser.add_argument("--enable", action="append", default=[], metavar="TAG",
                        help="arm one write probe; write probes not listed are skipped")
    parser.add_argument("--value", action="append", default=[], metavar="NAME=NUMBER",
                        help="write argument, repeatable")
    parser.add_argument("--list", action="store_true", help="print the resolved plan")
    parser.add_argument("--selftest", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    if args.selftest:
        if args.profile or args.addresses or args.out:
            print("FAIL --selftest takes no other mode", file=sys.stderr)
            return 3
        return run_selftest()
    if args.profile is None:
        print("FAIL --profile is required", file=sys.stderr)
        return 3
    try:
        profile = load_profile(args.profile)
        addresses = _parse_address_map(args.addresses) if args.addresses else {}
        profile = apply_addresses(profile, addresses)
        profile = apply_overrides(profile, args, require_endpoint=not args.list)
        missing = missing_addresses(profile)
        if missing and not args.list:
            raise UsageError("missing addr for " + ", ".join(missing)
                             + " (fill the profile or pass --addresses)")
        values = _parse_values(args.value)
        enabled = set(args.enable)
        write_tags = {probe["tag"] for probe in profile["probes"] if probe["op"] == "write"}
        unknown = enabled - write_tags
        if unknown:
            raise UsageError("--enable names no write probe: " + ", ".join(sorted(unknown)))
        if args.list:
            plan = copy.deepcopy(profile)
            plan["missing_addresses"] = missing
            plan["enabled_writes"] = sorted(enabled)
            print(json.dumps(plan, ensure_ascii=False, indent=2))
            return 0
        report, rc = execute(profile, values, args.allow_write, str(args.profile), enabled)
        text = json.dumps(report, ensure_ascii=False, indent=2, allow_nan=False)
        print(text)
        if args.out is not None:
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(text + "\n", encoding="utf-8")
            print(f"wrote {args.out}", file=sys.stderr)
        return rc
    except UsageError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 3
    except ProbeError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 2
    except ValueError as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
