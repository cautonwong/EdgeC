#!/usr/bin/env python3
"""Southbound -> semantic mapping -> northbound loopback domain sample.

One runnable loop, explicitly NOT real hardware / a real broker:

  southbound   Modbus TCP simulated meter (FC3) and DL/T 698.45
               simulated meter (GET-Request.Normal) on loopback,
               both serving the same three physical quantities;
  mapping      the hx ``edge_point_mapping`` table
               (targets/iems/mappings/iems_modbus_mapping.yaml, scheme
               B single source, validated by ``hx schema validate`` in
               CI) for the Modbus side and the semantic dictionary
               (catalog/semantic-dict/dict.json) for the 698 side.
               Scales, units, Chinese names and A-XDR types are read
               from those two sources at runtime -- this sample adds
               no point-table DSL and no generator, only the binding
               of three Modbus point names to three 698 OIs;
  northbound   MQTT 3.1.1 PUBLISH to a loopback fake broker carrying
               value/quality/source_ts/unit per point, and a DL/T
               698.45 master-station GET served by the sample acting
               as terminal, re-encoded with the dictionary scale.

The two southbound protocols must agree on the engineering value of
every quantity (their raw scales differ, e.g. GRID_POWER is raw watts
over Modbus but 0.1 W units over 698), so a drift in either the hx
mapping or the dictionary fails the sample instead of silently
publishing a wrong number.  A second, degraded cycle (Modbus
exception + corrupted 698 FCS) must propagate quality="bad": MQTT
publishes value=null with the bad quality and timestamp, and the 698
northbound answers DAR instead of the stale good value.

Usage: python3 examples/e2e-domain-sample/e2e_domain_sample.py
           [--root .] [--mapping PATH] [--dict PATH] [--now-ms N]
Prints one ``E2E_EVIDENCE {json}`` line; exit 0 only if every
end-to-end assertion holds.
"""

import argparse
import json
import os
import socket
import struct
import sys
import threading

# Binding only: Modbus point name (hx mapping) <-> 698 OI/OAD
# (semantic dictionary + dcu_router.h OAD definitions).  Every scale,
# unit, name and wire type below is loaded from those sources.
BINDINGS = (
    ("VOLTAGE_PHASE_A", "0x2000", 0x20000200),
    ("GRID_POWER", "0x2004", 0x20040200),
    ("GRID_FREQUENCY", "0x200F", 0x200F0200),
)

# Simulated meter truth, in engineering units, plus the fixed raw
# register / A-XDR values the simulated hardware serves.  The raw
# values are deliberately NOT derived from the loaded scales: real
# hardware does not know the point table, so a drifted mapping or
# dictionary scale must change the decoded engineering value and
# fail the agreement/truth assertions below.
TRUTH = {
    "VOLTAGE_PHASE_A": 220.5,    # V
    "GRID_POWER": 12345.0,       # W
    "GRID_FREQUENCY": 49.98,     # Hz
}
SIM_MODBUS_RAW = {"VOLTAGE_PHASE_A": 2205, "GRID_POWER": 12345,
                  "GRID_FREQUENCY": 4998}
SIM_698_RAW = {"VOLTAGE_PHASE_A": 2205, "GRID_POWER": 123450,
               "GRID_FREQUENCY": 4998}

METER_ADDR = bytes([0x01, 0x02, 0x03, 0x04, 0x05, 0x06])
TERMINAL_ADDR = bytes([0x11, 0x12, 0x13, 0x14, 0x15, 0x16])
MQTT_TOPIC = "edgec/e2e-domain/telemetry"
DAR_TEMPORARY_FAILURE = 2  # foundation/include/dlt698_codec.h

# A-XDR tags for the dictionary data_type strings used here
# (foundation/include/dlt698_codec.h dlt698_tag_t).
AXDR = {
    "long-unsigned": (18, ">H"),    # uint16
    "double-long": (5, ">i"),       # int32
}


class SampleError(Exception):
    pass


def _close(actual, expected, what):
    if actual is None or abs(actual - expected) > 1e-9:
        raise SampleError(f"{what}: {actual!r} != {expected!r}")


# ----------------------------------------------------------------------
# Mapping sources: hx edge_point_mapping + semantic dictionary
# ----------------------------------------------------------------------

def _scalar(text):
    text = text.strip().strip("\"'")
    try:
        return int(text)
    except ValueError:
        pass
    try:
        return float(text)
    except ValueError:
        return text


def _parse_mapping_minimal(text):
    """Fallback reader for the flat edge_point_mapping YAML shape."""
    points, current, in_points = [], None, False
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line == "points:":
            in_points = True
            continue
        if not in_points:
            continue
        if line.startswith("- "):
            if current is not None:
                points.append(current)
            current, line = {}, line[2:]
        if current is None or ":" not in line:
            continue
        key, _, value = line.partition(":")
        key, value = key.strip(), value.strip()
        if value.startswith("{"):
            current[key] = {
                k.strip(): _scalar(v)
                for k, _, v in (p.partition(":")
                                for p in value.strip("{}").split(","))
            }
        else:
            current[key] = _scalar(value)
    if current is not None:
        points.append(current)
    return {"kind": "edge_point_mapping", "points": points}


def load_mapping(path):
    with open(path, encoding="utf-8") as handle:
        text = handle.read()
    try:
        import yaml
        doc = yaml.safe_load(text)
    except ImportError:
        doc = _parse_mapping_minimal(text)
    if not isinstance(doc, dict) or doc.get("kind") != "edge_point_mapping":
        raise SampleError(f"{path}: not an edge_point_mapping document")
    points = {}
    for point in doc.get("points") or []:
        points[point["name"]] = point
    return points


def load_dict(path):
    with open(path, encoding="utf-8") as handle:
        doc = json.load(handle)
    if doc.get("kind") != "semantic_dict":
        raise SampleError(f"{path}: not a semantic_dict document")
    return {(e["protocol"], e["id"]): e for e in doc["entries"]}


def build_bindings(mapping_points, dict_entries):
    """Resolve + cross-check every binding against both sources."""
    resolved = []
    for name, oi, oad in BINDINGS:
        point = mapping_points.get(name)
        if point is None:
            raise SampleError(f"hx mapping has no point {name}")
        entry = dict_entries.get(("DLT698.45", oi))
        if entry is None:
            raise SampleError(f"semantic dict has no DLT698.45 {oi}")
        if point.get("unit") != entry.get("unit"):
            raise SampleError(
                f"{name}/{oi}: unit drift hx={point.get('unit')!r} "
                f"dict={entry.get('unit')!r}")
        if entry.get("data_type") not in AXDR:
            raise SampleError(
                f"{oi}: unsupported dict data_type "
                f"{entry.get('data_type')!r}")
        if entry.get("scale_exp") is None or point.get("scale") is None:
            raise SampleError(f"{name}/{oi}: missing scale in a source")
        address = point.get("address") or {}
        for field in ("unit_id", "fc", "addr", "reg_type", "count"):
            if field not in address:
                raise SampleError(f"{name}: mapping address lacks {field}")
        resolved.append({
            "name": name, "oi": oi, "oad": oad,
            "name_zh": entry.get("name_zh"), "unit": entry["unit"],
            "modbus_scale": float(point["scale"]),
            "dict_scale": 10.0 ** int(entry["scale_exp"]),
            "data_type": entry["data_type"], "address": address,
            "min": point.get("min"), "max": point.get("max"),
        })
    return resolved


# ----------------------------------------------------------------------
# Wire helpers (Modbus TCP MBAP, DL/T 698.45, MQTT 3.1.1)
# ----------------------------------------------------------------------

def _read_exact(conn, size):
    chunks = []
    while size:
        chunk = conn.recv(size)
        if not chunk:
            raise SampleError("peer closed the connection early")
        chunks.append(chunk)
        size -= len(chunk)
    return b"".join(chunks)


def fcs16(data):
    """DL/T 698.45 FCS16 (reflected CRC-16, poly 0x8408, init/xor FFFF)."""
    fcs = 0xFFFF
    for byte in data:
        fcs ^= byte
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    return fcs ^ 0xFFFF


def dlt698_frame(ctrl, addr, apdu):
    body = struct.pack("<H", 0) + bytes([ctrl, (len(addr) - 1) & 0x3F])
    body += addr + b"\x10"  # CA (client address)
    total = 1 + len(body) + 2 + len(apdu) + 2 + 1
    body = struct.pack("<H", (total - 2) & 0x3FFF) + body[2:]
    body += struct.pack("<H", fcs16(body)) + apdu
    return b"\x68" + body + struct.pack("<H", fcs16(body)) + b"\x16"


def dlt698_parse(frame):
    if len(frame) < 12 or frame[0] != 0x68 or frame[-1] != 0x16:
        raise SampleError(f"bad 698 frame head/tail: {frame.hex()}")
    length = struct.unpack("<H", frame[1:3])[0] & 0x3FFF
    if length != len(frame) - 2:
        raise SampleError(f"698 length {length} != {len(frame) - 2}")
    addr_len = (frame[4] & 0x3F) + 1
    hcs_off = 5 + addr_len + 1
    if struct.unpack("<H", frame[hcs_off:hcs_off + 2])[0] != \
            fcs16(frame[1:hcs_off]):
        raise SampleError("698 HCS mismatch")
    if struct.unpack("<H", frame[-3:-1])[0] != fcs16(frame[1:-3]):
        raise SampleError("698 FCS mismatch")
    return frame[3], frame[5:5 + addr_len], frame[hcs_off + 2:-3]


def dlt698_read_frame(conn):
    buf = b""
    while len(buf) < 3 or len(buf) < (
            (struct.unpack("<H", buf[1:3])[0] & 0x3FFF) + 2):
        chunk = conn.recv(4096)
        if not chunk:
            raise SampleError("698 peer closed early")
        buf += chunk
    return buf


def axdr_encode(data_type, raw):
    tag, fmt = AXDR[data_type]
    return bytes([tag]) + struct.pack(fmt, raw)


def axdr_decode(data_type, data):
    tag, fmt = AXDR[data_type]
    if len(data) != 1 + struct.calcsize(fmt) or data[0] != tag:
        raise SampleError(f"A-XDR {data_type} mismatch: {data.hex()}")
    return struct.unpack(fmt, data[1:])[0]


def _mqtt_string(text):
    raw = text.encode("utf-8")
    return struct.pack(">H", len(raw)) + raw


def _mqtt_packet(first_byte, body):
    remaining, encoded = len(body), bytearray()
    while True:
        digit = remaining % 128
        remaining //= 128
        if remaining:
            digit |= 0x80
        encoded.append(digit)
        if not remaining:
            break
    return bytes([first_byte]) + bytes(encoded) + body


def _mqtt_read_packet(conn):
    first = _read_exact(conn, 1)[0]
    multiplier, remaining = 1, 0
    while True:
        digit = _read_exact(conn, 1)[0]
        remaining += (digit & 0x7F) * multiplier
        multiplier *= 128
        if not digit & 0x80:
            break
    return first, _read_exact(conn, remaining) if remaining else b""


# ----------------------------------------------------------------------
# Loopback simulated peers (not real hardware / broker)
# ----------------------------------------------------------------------

class _Listener(threading.Thread):
    def __init__(self):
        super().__init__(daemon=True)
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(4)
        self.port = self.listener.getsockname()[1]
        self.error = None
        self.closed = False

    def serve(self, handler):
        try:
            while True:
                conn, _ = self.listener.accept()
                conn.settimeout(15)
                with conn:
                    if handler(conn) is False:
                        break
        except Exception as exc:  # surfaced by join_checked()
            if not self.closed:
                self.error = exc
        finally:
            self.listener.close()

class SimModbusMeter(_Listener):
    """Modbus TCP meter: FC3 reads from a fixed register image
    (SIM_MODBUS_RAW at the hx mapping addresses).  ``degraded``
    answers the voltage read with an exception response instead."""

    def __init__(self, bindings):
        super().__init__()
        self.degraded = False
        self.registers = {}
        self.voltage_addr = None
        for binding in bindings:
            if binding["name"] == "VOLTAGE_PHASE_A":
                self.voltage_addr = binding["address"]["addr"]
            addr = binding["address"]
            raw = SIM_MODBUS_RAW[binding["name"]]
            if addr["count"] == 1:
                self.registers[addr["addr"]] = raw & 0xFFFF
            elif addr["count"] == 2:  # U32, high word first (ABCD)
                self.registers[addr["addr"]] = (raw >> 16) & 0xFFFF
                self.registers[addr["addr"] + 1] = raw & 0xFFFF
            else:
                raise SampleError(f"{binding['name']}: count unsupported")

    def run(self):
        def handler(conn):
            header = _read_exact(conn, 7)  # MBAP: tid pid len unit
            tid, pid, length, unit = struct.unpack(">HHHB", header)
            pdu = _read_exact(conn, length - 1)
            if pid != 0 or len(pdu) != 5 or pdu[0] != 3:
                raise SampleError(f"modbus request mismatch: {pdu.hex()}")
            start, count = struct.unpack(">HH", pdu[1:5])
            if self.degraded and start == self.voltage_addr:
                body = bytes([unit, 0x83, 0x02])  # exception, bad addr
            else:
                regs = b"".join(
                    struct.pack(">H", self.registers[start + i])
                    for i in range(count))
                body = bytes([unit, 3, len(regs)]) + regs
            conn.sendall(struct.pack(">HHH", tid, 0, len(body)) + body)
            return True
        self.serve(handler)


class Sim698Meter(_Listener):
    """DL/T 698.45 meter answering GET-Request.Normal per OAD with
    fixed raw values (SIM_698_RAW).  ``degraded`` corrupts the FCS
    of the voltage response."""

    def __init__(self, bindings):
        super().__init__()
        self.degraded = False
        self.by_oad = {b["oad"]: b for b in bindings}

    def run(self):
        def handler(conn):
            ctrl, addr, apdu = dlt698_parse(dlt698_read_frame(conn))
            if ctrl != 0x43 or addr != METER_ADDR:
                raise SampleError(f"698 south ctrl/addr: {ctrl:#x}")
            if apdu[:2] != b"\x05\x01" or apdu[7:] != b"\x00":
                raise SampleError(f"698 GET APDU mismatch: {apdu.hex()}")
            oad = struct.unpack(">I", apdu[3:7])[0]
            binding = self.by_oad.get(oad)
            if binding is None:
                raise SampleError(f"698 GET unknown OAD {oad:08x}")
            raw = SIM_698_RAW[binding["name"]]
            resp = (b"\x85\x01" + apdu[2:3] + struct.pack(">I", oad)
                    + b"\x01" + axdr_encode(binding["data_type"], raw)
                    + b"\x00\x00")
            frame = bytearray(dlt698_frame(0xC3, METER_ADDR, resp))
            if self.degraded and binding["name"] == "VOLTAGE_PHASE_A":
                frame[-3] ^= 0xFF  # break FCS: client must reject
            conn.sendall(bytes(frame))
            return True
        self.serve(handler)


class FakeBroker(_Listener):
    """Minimal MQTT 3.1.1 loopback broker; records every PUBLISH."""

    def __init__(self):
        super().__init__()
        self.publishes = []

    def run(self):
        def handler(conn):
            first, _body = _mqtt_read_packet(conn)
            if first >> 4 != 1:
                raise SampleError(f"expected CONNECT, got {first >> 4}")
            conn.sendall(b"\x20\x02\x00\x00")  # CONNACK accepted
            while True:
                first, body = _mqtt_read_packet(conn)
                kind = first >> 4
                if kind == 3:  # PUBLISH
                    topic_len = struct.unpack(">H", body[:2])[0]
                    topic = body[2:2 + topic_len].decode("utf-8")
                    payload = json.loads(body[2 + topic_len:].decode())
                    self.publishes.append((topic, payload))
                elif kind == 12:  # PINGREQ
                    conn.sendall(b"\xd0\x00")
                elif kind == 14:  # DISCONNECT
                    return True
                else:
                    raise SampleError(f"unexpected MQTT type {kind}")
        self.serve(handler)


class North698Terminal(_Listener):
    """Sample as 698 terminal: serves master GETs from the latest
    unified samples; bad quality answers DAR, never a stale value."""

    def __init__(self, bindings):
        super().__init__()
        self.by_oad = {b["oad"]: b for b in bindings}
        self.samples = {}

    def run(self):
        def handler(conn):
            ctrl, addr, apdu = dlt698_parse(dlt698_read_frame(conn))
            if ctrl != 0x43 or addr != TERMINAL_ADDR:
                raise SampleError(f"698 north ctrl/addr: {ctrl:#x}")
            if apdu[:2] != b"\x05\x01" or apdu[7:] != b"\x00":
                raise SampleError(f"698 north GET APDU: {apdu.hex()}")
            oad = struct.unpack(">I", apdu[3:7])[0]
            binding = self.by_oad.get(oad)
            sample = self.samples.get(binding["name"]) if binding else None
            head = b"\x85\x01" + apdu[2:3] + struct.pack(">I", oad)
            if sample is None or sample["quality"] != "good":
                resp = head + bytes([0x00, DAR_TEMPORARY_FAILURE, 0, 0])
            else:
                raw = round(sample["value"] / binding["dict_scale"])
                resp = (head + b"\x01"
                        + axdr_encode(binding["data_type"], raw)
                        + b"\x00\x00")
            conn.sendall(dlt698_frame(0xC3, TERMINAL_ADDR, resp))
            return True
        self.serve(handler)


# ----------------------------------------------------------------------
# Acquisition + unified semantic samples
# ----------------------------------------------------------------------

def read_modbus(port, binding, tid):
    addr = binding["address"]
    pdu = struct.pack(">BHH", addr["fc"], addr["addr"], addr["count"])
    frame = struct.pack(">HHHB", tid, 0, len(pdu) + 1,
                        addr["unit_id"]) + pdu
    with socket.create_connection(("127.0.0.1", port), timeout=10) as conn:
        conn.sendall(frame)
        header = _read_exact(conn, 7)
        r_tid, _pid, length, _unit = struct.unpack(">HHHB", header)
        body = _read_exact(conn, length - 1)
    if r_tid != tid:
        raise SampleError(f"modbus tid {r_tid} != {tid}")
    if body[0] == (addr["fc"] | 0x80):
        raise SampleError(f"modbus exception code {body[1]}")
    if body[0] != addr["fc"] or body[1] != 2 * addr["count"]:
        raise SampleError(f"modbus response mismatch: {body.hex()}")
    regs = struct.unpack(f">{addr['count']}H", body[2:])
    raw = regs[0] if addr["count"] == 1 else (regs[0] << 16) | regs[1]
    return raw, raw * binding["modbus_scale"]


def read_698(port, binding, piid, addr=METER_ADDR):
    apdu = b"\x05\x01" + bytes([piid]) \
        + struct.pack(">I", binding["oad"]) + b"\x00"
    with socket.create_connection(("127.0.0.1", port), timeout=10) as conn:
        conn.sendall(dlt698_frame(0x43, addr, apdu))
        frame = dlt698_read_frame(conn)
    ctrl, r_addr, resp = dlt698_parse(frame)
    if ctrl != 0xC3 or r_addr != addr:
        raise SampleError(f"698 response ctrl/addr mismatch: {ctrl:#x}")
    if resp[:2] != b"\x85\x01" or resp[2] != piid:
        raise SampleError(f"698 response APDU mismatch: {resp.hex()}")
    if struct.unpack(">I", resp[3:7])[0] != binding["oad"]:
        raise SampleError("698 response OAD mismatch")
    if resp[7] == 0x00:  # DAR choice: no data
        return None, resp[8]
    if resp[7] != 0x01 or resp[-2:] != b"\x00\x00":
        raise SampleError(f"698 response tail mismatch: {resp.hex()}")
    raw = axdr_decode(binding["data_type"], resp[8:-2])
    return raw, None


def acquire(bindings, modbus_port, meter698_port, now_ms):
    """One cycle: both southbound protocols -> unified samples.

    A point is good only when both protocols read cleanly and agree
    on the engineering value; any failure degrades that point to
    quality="bad", value=None (never a half-trusted number)."""
    samples = {}
    for index, binding in enumerate(bindings):
        sample = {
            "name": binding["name"], "name_zh": binding["name_zh"],
            "unit": binding["unit"], "oi": binding["oi"],
            "oad": f"{binding['oad']:08x}", "value": None,
            "quality": "bad", "source_ts": now_ms, "sources": {},
        }
        try:
            m_raw, m_value = read_modbus(modbus_port, binding, index + 1)
            d_raw, dar = read_698(meter698_port, binding, index + 1)
            if dar is not None:
                raise SampleError(f"698 south DAR {dar}")
            d_value = d_raw * binding["dict_scale"]
            _close(m_value, d_value,
                   f"{binding['name']} modbus/698 agreement")
            _close(m_value, TRUTH[binding["name"]],
                   f"{binding['name']} vs simulated truth")
            if binding["min"] is not None and not (
                    binding["min"] <= m_value <= binding["max"]):
                raise SampleError(f"{binding['name']} out of mapping range")
            sample.update(value=m_value, quality="good", sources={
                "modbus": {"raw": m_raw, "scale": binding["modbus_scale"]},
                "dlt698": {"raw": d_raw, "scale": binding["dict_scale"]},
            })
        except SampleError as exc:
            sample["error"] = str(exc)
        samples[binding["name"]] = sample
    return samples


# ----------------------------------------------------------------------
# Northbound: MQTT publish + 698 master readback
# ----------------------------------------------------------------------

def publish_mqtt(port, samples, now_ms):
    payload = {
        "source_ts": now_ms,
        "points": [{
            "name": s["name"], "name_zh": s["name_zh"], "unit": s["unit"],
            "value": s["value"], "quality": s["quality"],
            "source_ts": s["source_ts"],
        } for s in samples.values()],
    }
    with socket.create_connection(("127.0.0.1", port), timeout=10) as conn:
        connect = (_mqtt_string("MQTT") + bytes([4, 0x02])
                   + struct.pack(">H", 60)
                   + _mqtt_string("edgec-e2e-domain"))
        conn.sendall(_mqtt_packet(0x10, connect))
        first, body = _mqtt_read_packet(conn)
        if first >> 4 != 2 or body != b"\x00\x00":
            raise SampleError(f"CONNACK rejected: {first:#x} {body.hex()}")
        body = _mqtt_string(MQTT_TOPIC) + json.dumps(
            payload, ensure_ascii=False,
            separators=(",", ":")).encode("utf-8")
        conn.sendall(_mqtt_packet(0x30, body))
        conn.sendall(_mqtt_packet(0xC0, b""))  # PINGREQ
        first, _ = _mqtt_read_packet(conn)
        if first >> 4 != 13:
            raise SampleError(f"expected PINGRESP, got {first >> 4}")
        conn.sendall(_mqtt_packet(0xE0, b""))  # DISCONNECT
    return payload


def master_read_698(port, bindings):
    """Act as the 698 master station; return {name: (value, dar)}."""
    result = {}
    for index, binding in enumerate(bindings):
        raw, dar = read_698(port, binding, index + 1, addr=TERMINAL_ADDR)
        value = None if dar is not None else raw * binding["dict_scale"]
        result[binding["name"]] = (value, dar)
    return result


def check_north(samples, mqtt_payload, master, now_ms, expect_good):
    if mqtt_payload["source_ts"] != now_ms:
        raise SampleError("MQTT source_ts did not propagate")
    by_name = {p["name"]: p for p in mqtt_payload["points"]}
    for name, sample in samples.items():
        point = by_name.get(name)
        if point is None:
            raise SampleError(f"MQTT payload lacks {name}")
        if point["quality"] != sample["quality"] or \
                point["source_ts"] != now_ms or \
                point["unit"] != sample["unit"]:
            raise SampleError(f"MQTT {name} quality/ts/unit drift: {point}")
        value, dar = master[name]
        if name in expect_good:
            _close(point["value"], TRUTH[name], f"MQTT {name} value")
            _close(value, TRUTH[name], f"698 north {name} value")
            if dar is not None or sample["quality"] != "good":
                raise SampleError(f"{name} must be good end to end")
        else:
            if point["value"] is not None or \
                    point["quality"] != "bad":
                raise SampleError(f"MQTT {name} must publish bad/null")
            if value is not None or dar != DAR_TEMPORARY_FAILURE:
                raise SampleError(
                    f"698 north {name} must answer DAR, got {value}/{dar}")


def run(mapping_path, dict_path, now_ms):
    bindings = build_bindings(load_mapping(mapping_path),
                              load_dict(dict_path))
    modbus_meter = SimModbusMeter(bindings)
    meter698 = Sim698Meter(bindings)
    broker = FakeBroker()
    terminal = North698Terminal(bindings)
    for peer in (modbus_meter, meter698, broker, terminal):
        peer.start()
    evidence = {"loopback_only": True, "source_ts": now_ms, "cycles": {}}
    try:
        # Cycle 1: clean acquisition, both northbound paths agree.
        samples = acquire(bindings, modbus_meter.port, meter698.port,
                          now_ms)
        terminal.samples = samples
        payload = publish_mqtt(broker.port, samples, now_ms)
        master = master_read_698(terminal.port, bindings)
        check_north(samples, payload, master, now_ms,
                    expect_good=set(TRUTH))
        evidence["cycles"]["good"] = {
            "samples": samples,
            "mqtt_topic": MQTT_TOPIC,
            "mqtt_points": payload["points"],
            "dlt698_master": {k: v[0] for k, v in master.items()},
        }
        # Cycle 2: degraded southbound for voltage only.  Quality must
        # propagate; the other points stay good, proving per-point
        # isolation rather than a global failure flag.
        modbus_meter.degraded = True
        meter698.degraded = True
        bad_ts = now_ms + 1000
        samples = acquire(bindings, modbus_meter.port, meter698.port,
                          bad_ts)
        terminal.samples = samples
        payload = publish_mqtt(broker.port, samples, bad_ts)
        master = master_read_698(terminal.port, bindings)
        check_north(samples, payload, master, bad_ts,
                    expect_good=set(TRUTH) - {"VOLTAGE_PHASE_A"})
        evidence["cycles"]["degraded"] = {
            "samples": samples,
            "mqtt_points": payload["points"],
            "dlt698_master": {
                k: {"value": v[0], "dar": v[1]} for k, v in master.items()
            },
        }
    finally:
        # Closing listeners ends the serve loops; broker needs one
        # last connection to observe DISCONNECT semantics already
        # exercised per publish, so just close everything.
        for peer in (modbus_meter, meter698, broker, terminal):
            peer.closed = True
            peer.listener.close()
    if len(broker.publishes) != 2 or \
            any(topic != MQTT_TOPIC for topic, _ in broker.publishes):
        raise SampleError(f"broker publishes mismatch: {broker.publishes}")
    for peer, what in ((modbus_meter, "modbus meter"),
                       (meter698, "698 meter"), (terminal, "698 terminal"),
                       (broker, "mqtt broker")):
        if peer.error is not None:
            raise SampleError(f"{what}: {peer.error}")
    evidence["bindings"] = [{
        "name": b["name"], "oi": b["oi"], "oad": f"{b['oad']:08x}",
        "name_zh": b["name_zh"], "unit": b["unit"],
        "modbus_scale": b["modbus_scale"], "dict_scale": b["dict_scale"],
        "data_type": b["data_type"],
    } for b in bindings]
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    parser.add_argument("--mapping", default=None,
                        help="hx edge_point_mapping YAML (default: iems)")
    parser.add_argument("--dict", default=None,
                        help="semantic dictionary JSON (default: catalog)")
    parser.add_argument("--now-ms", type=int, default=1720000000000)
    args = parser.parse_args()
    root = os.path.abspath(args.root)
    mapping = args.mapping or os.path.join(
        root, "targets/iems/mappings/iems_modbus_mapping.yaml")
    dictionary = args.dict or os.path.join(
        root, "catalog/semantic-dict/dict.json")
    try:
        evidence = run(mapping, dictionary, args.now_ms)
    except (SampleError, OSError, ValueError, KeyError) as exc:
        print(f"e2e-domain-sample FAILED: {exc}", file=sys.stderr)
        return 1
    print("E2E_EVIDENCE " + json.dumps(evidence, ensure_ascii=False,
                                       sort_keys=True))
    print("e2e-domain-sample ok: Modbus+698 southbound -> hx mapping / "
          "semantic dict -> MQTT + 698 master northbound, value/quality/"
          "source_ts asserted (loopback simulators, not real hardware)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
