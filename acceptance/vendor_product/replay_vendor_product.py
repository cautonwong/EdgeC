#!/usr/bin/env python3
"""Product-level replay of the 24 vendor simulator traces through EdgeC iems.

Unlike the earlier adapter-library harness, this drives the real product binary:
each trace's template/device config is staged under a temp EDGE_CONFIG_DIR, the
product polls a Python Modbus/TCP simulator, and the schedule is issued through
the product's OPC UA expert methods (ua_set_function / ua_get_function). Writes
must travel the product path: expert method -> iems_vendor adapter -> aggregate
root (shadow/write_enable gate) -> execution port -> Modbus driver -> simulator.

Comparison is per product-visible semantics:
  - expert-call outputs: set info vs trace commands[].adapter_rc; get
    (data, info) vs trace decoded.functions[fn];
  - southbound writes: ordered (fc, address, values);
  - polled read registers: (fc, register) -> first response word, restricted to
    the trace's model.read registers;
  - simulator final registers.

v3-only artifacts are out of scope: decoded.functions._tags (v3 device-tag UA
nodes) is not exposed by the EdgeC product; per-register reads cover the same
values. Provenance stays `edgec-product/simulator`: simulator only, never
Verified.

Usage:
  replay_vendor_product.py --product <iems> --probe <opcua_method_probe> \
      --traces <vendor-sim-2026-12-12> [--out DIR] [--vendor NAME ...]
"""
from __future__ import annotations

import argparse
import copy
import json
import math
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GOLDEN_PORT = ROOT / "tools/migration/golden/port/port_config.json"

_CHILDREN: list[subprocess.Popen] = []


def _terminate_children(signum, _frame):
    for child in list(_CHILDREN):
        try:
            child.terminate()
        except OSError:
            pass
    raise SystemExit(128 + signum)


signal.signal(signal.SIGTERM, _terminate_children)
signal.signal(signal.SIGINT, _terminate_children)
GOLDEN_EMS = ROOT / "tools/migration/golden/ems/ems_cfg.json"
SKIP = {"coverage.json"}


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


class Simulator:
    """Modbus/TCP + Modbus-RTU (high-byte-first CRC) slave that records MBAP trace frames.

    The trace traffic is MBAP; a second ModbusRTUHiCRC device on the same bus
    polls static fire-input tags as RTU frames. RTU frames are answered but not
    recorded, because the trace comparison ignores extra product polls.
    """

    def __init__(self, seed: dict):
        self.regs = {int(k): int(v) & 0xFFFF for k, v in seed.items()}
        self.frames: list[dict] = []
        self.lock = threading.Lock()
        self.stop = threading.Event()
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.port = self.sock.getsockname()[1]
        self.t0 = time.monotonic()
        self.thread = threading.Thread(target=self._accept, daemon=True)

    def start(self):
        self.thread.start()
        return self

    def _accept(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    @staticmethod
    def _rtu_crc(data: bytes) -> int:
        crc = 0xFFFF
        for byte in data:
            crc ^= byte
            for _ in range(8):
                crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
        return crc

    def _handle_rtu(self, unit: int, pdu: bytes) -> bytes | None:
        if not pdu:
            return None
        fc = pdu[0]
        if fc in (3, 4) and len(pdu) == 5:
            addr, count = struct.unpack(">HH", pdu[1:5])
            words = [self.regs.get(addr + i, 0) for i in range(count)]
            resp_pdu = bytes([fc, 2 * count]) + b"".join(struct.pack(">H", w) for w in words)
        elif fc == 6 and len(pdu) == 5:
            addr, value = struct.unpack(">HH", pdu[1:5])
            self.regs[addr] = value
            resp_pdu = pdu[:5]
        elif fc == 16 and len(pdu) >= 6:
            addr, count, _bc = struct.unpack(">HHB", pdu[1:6])
            vals = [struct.unpack(">H", pdu[6 + 2 * i:8 + 2 * i])[0] for i in range(count)]
            for i, value in enumerate(vals):
                self.regs[addr + i] = value
            resp_pdu = pdu[:5]
        else:
            resp_pdu = bytes([fc | 0x80, 1])
        frame = bytes([unit]) + resp_pdu
        return frame + struct.pack(">H", self._rtu_crc(frame))

    def _serve(self, conn: socket.socket):
        buf = b""
        try:
            while not self.stop.is_set():
                chunk = conn.recv(4096)
                if not chunk:
                    return
                buf += chunk
                while True:
                    if len(buf) >= 2 and buf[0] == 0xF7:
                        if len(buf) < 8:
                            break
                        qty = struct.unpack(">H", buf[4:6])[0]
                        total = 9 + 2 * qty if buf[1] == 16 else 8
                        if len(buf) < total:
                            break
                        frame = buf[:total]
                        buf = buf[total:]
                        if self._rtu_crc(frame[:-2]) != struct.unpack(">H", frame[-2:])[0]:
                            continue
                        resp = self._handle_rtu(frame[0], frame[1:-2])
                        if resp:
                            conn.sendall(resp)
                        continue
                    if len(buf) < 7:
                        break
                    tid, proto, length, unit = struct.unpack(">HHHB", buf[:7])
                    total = 6 + length
                    if proto != 0 or length < 2 or length > 260:
                        break
                    if len(buf) < total:
                        break
                    frame = buf[:total]
                    buf = buf[total:]
                    t_ms = int((time.monotonic() - self.t0) * 1000)
                    resp = self._handle(frame[7:], tid, unit)
                    with self.lock:
                        self.frames.append(
                            {"t_ms": t_ms,
                             "request": frame.hex(),
                             "response": resp.hex() if resp else None})
                    if resp:
                        conn.sendall(resp)
        except OSError:
            pass
        finally:
            conn.close()

    def _handle(self, pdu: bytes, tid: int, unit: int) -> bytes | None:
        fc = pdu[0]
        if fc in (3, 4):
            addr, count = struct.unpack(">HH", pdu[1:5])
            words = [self.regs.get(addr + i, 0) for i in range(count)]
            resp_pdu = bytes([fc, 2 * count]) + b"".join(struct.pack(">H", w) for w in words)
        elif fc == 6:
            addr, value = struct.unpack(">HH", pdu[1:5])
            self.regs[addr] = value
            resp_pdu = pdu[:5]
        elif fc == 16:
            addr, count, _bc = struct.unpack(">HHB", pdu[1:6])
            vals = [struct.unpack(">H", pdu[6 + 2 * i:8 + 2 * i])[0] for i in range(count)]
            for i, value in enumerate(vals):
                self.regs[addr + i] = value
            resp_pdu = pdu[:5]
        else:
            resp_pdu = bytes([fc | 0x80, 1])
        header = struct.pack(">HHHB", tid, 0, len(resp_pdu) + 1, unit)
        return header + resp_pdu

    def snapshot(self) -> dict:
        with self.lock:
            return {str(k): v for k, v in sorted(self.regs.items())}

    def frame_copy(self) -> list[dict]:
        with self.lock:
            return list(self.frames)

    def close(self):
        self.stop.set()
        try:
            self.sock.close()
        except OSError:
            pass


def _req_hex(frame: dict) -> str:
    req = frame["request"]
    return req["hex"] if isinstance(req, dict) else req


def _resp_hex(frame: dict) -> str | None:
    resp = frame.get("response")
    if isinstance(resp, dict):
        return resp.get("hex")
    return resp


def parse_frames(frames: list[dict]) -> tuple[dict, list]:
    reads: dict[tuple[int, int], int] = {}
    writes: list[tuple[int, int, tuple]] = []
    for frame in frames:
        req = bytes.fromhex(_req_hex(frame))
        fc = req[7]
        if fc in (3, 4):
            addr, count = struct.unpack(">HH", req[8:12])
            resp_hex = _resp_hex(frame)
            if not resp_hex:
                continue
            resp = bytes.fromhex(resp_hex)
            byte_count = resp[8]
            words = [struct.unpack(">H", resp[9 + 2 * i:11 + 2 * i])[0]
                     for i in range(byte_count // 2)]
            for i, word in enumerate(words):
                reads.setdefault((fc, addr + i), word)
        elif fc == 6:
            addr, value = struct.unpack(">HH", req[8:12])
            writes.append((fc, addr, (value,)))
        elif fc == 16:
            addr, count = struct.unpack(">HH", req[8:12])
            vals = tuple(struct.unpack(">H", req[13 + 2 * i:15 + 2 * i])[0]
                         for i in range(count))
            writes.append((fc, addr, vals))
    return reads, writes


def write_file(path: Path, obj):
    path.write_text(json.dumps(obj, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def stage(root: Path, trace: dict, sim_port: int, ua_port: int):
    (root / "template").mkdir(parents=True, exist_ok=True)
    (root / "alarminfo/zh_CN").mkdir(parents=True, exist_ok=True)
    (root / "lc").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(GOLDEN_PORT, root / "port_config.json")
    # The product opens node->write_enable from the observe tick; without an
    # EMS config the gate stays closed and the vendor set path is denied.
    shutil.copyfile(GOLDEN_EMS, root / "ems_cfg.json")

    template_name = f"{trace['vendor']}_SIM.json"
    template = copy.deepcopy(trace["config"]["template"])
    # Declaring one DIDO tag selects the static 7001..7010 poll block. Those
    # registers are zero in every simulator seed and are used as safe fire
    # inputs; the trace comparison ignores extra product polls.
    read_reg = template.setdefault("read_reg", [])
    if not any(e.get("tag") == "DIDO_REG0" for e in read_reg):
        read_reg.append({"tag": "DIDO_REG0", "prot": [3, "40001", "uint", "AB"]})
    write_file(root / "template" / template_name, template)
    write_file(root / "device_config.json", {
        "schema_version": "1.0.0",
        "dev_class": [{
            "type": trace.get("device_type", "PCS"),
            "devs": [{
                "no": "VEND",
                "name": "VendorSim",
                "channel": f"127.0.0.1:{sim_port}",
                "protocol": "modbus_tcp",
                "template": template_name,
                "addr": "1",
                "user_def": "",
            }, {
                # Symbolic RS485_1 channel maps to local bus 0 so the poll
                # scheduler creates tasks for the static fire-input points.
                # Unit 0xF7 lets the simulator distinguish RTU polls from MBAP.
                "no": "FIRE",
                "name": "FireInputs",
                "channel": "RS485_1",
                "protocol": "modbus_rtu",
                "template": template_name,
                "addr": "247",
                "user_def": "",
            }],
        }],
    })
    write_file(root / "vendor_cfg.json", {
        "schema_version": "1.0.0",
        "enabled": True,
        "devices": [{"device": "VEND", "adapter": trace["adapter_compatible"][0], "bus": 0}],
    })
    write_file(root / "launch.json", {
        "schema": "iems-g5-launch/v1",
        "capabilities": {"pcs_control": {"state": "new"}},
    })
    # The fail-closed fire interlock requires 20 live input tags: 7 Modbus
    # points + 10 DIDO points (zero in every simulator seed) + 3 health gates
    # refreshed every health tick with fresh timestamps.
    write_file(root / "system_cfg.json", {
        "schema_version": "1.0.0",
        "pcs_write_enable": True,
        "bess_cabinet_count": 1,
        "fire_input_tags": [
            1004, 1005, 1006, 4001,
            7001, 7002, 7003, 7004, 7005, 7006, 7007, 7008, 7009, 7010,
            8001, 8003, 8004,
            9001, 9002, 9003,
        ],
    })
    write_file(root / "opcua_cfg.json", {
        "schema_version": "1.0.0", "enabled": True, "port": ua_port,
        "history": False, "write_enable": True, "points": [1001]})
    write_file(root / "alarminfo/zh_CN/alarm_def.json", {"lang": "zh_CN", "vendor_models": []})


def wait_port(port: int, proc: subprocess.Popen, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            return False
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def call_method(probe: Path, port: int, method: str, args: list[str], timeout=10) -> dict:
    try:
        done = subprocess.run([str(probe), str(port), method, *args],
                              capture_output=True, text=True, timeout=timeout)
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {"rc": None, "output": None, "error": f"{type(exc).__name__}: {exc}"}
    output = None
    for line in done.stdout.splitlines():
        if line.startswith("OUT 0="):
            output = line[len("OUT 0="):]
            break
    return {"rc": done.returncode, "output": output,
            "error": None if done.returncode == 0 else (done.stderr.strip() or "probe failed")}


def parse_output(output: str | None) -> dict | None:
    if not output:
        return None
    try:
        return json.loads(output)
    except ValueError:
        return None


def declared_read_regs(trace: dict) -> set:
    """(fc, register) pairs the trace declares as adapter read tags.

    The trace's `model.read[].address` is authoritative; a tag that also appears
    in write_reg can use a different write register (v3 allows that).
    """
    regs = set()
    tpl = trace.get("config", {}).get("template", {})
    entries = {e.get("tag"): e for e in (tpl.get("read_reg") or [])}
    for entry in trace.get("model", {}).get("read", []):
        te = entries.get(entry.get("tag"))
        fc = int(te["prot"][0]) if te else 3
        if "address" in entry:
            addr = int(entry["address"])
        elif te:
            addr = int(str(te["prot"][1]), 0)
        else:
            continue
        width = 2 if entry.get("type") == "float" else 1
        for i in range(width):
            regs.add((fc, addr + i))
    return regs


def trace_read_keys(trace: dict) -> set:
    """Registers the trace actually polled (its read contract)."""
    reads, _ = parse_frames(trace.get("frames", []))
    declared = declared_read_regs(trace)
    return {key for key in reads if key in declared}


def run_one(trace: dict, product: Path, probe: Path, work: Path) -> dict:
    vendor = trace["vendor"]
    sim = Simulator(trace["simulator"]["registers_seed"]).start()
    ua_port = free_port()
    stage_dir = work / vendor / "stage"
    stage(stage_dir, trace, sim.port, ua_port)

    env = dict(os.environ)
    env.update({
        "EDGE_CONFIG_DIR": str(stage_dir),
        "EDGE_DB_PATH": str(work / vendor / "iems.db"),
        "EDGE_WAL_PATH": str(work / vendor / "wal.log"),
        "EDGE_SNAP_PATH": str(work / vendor / "snap.bin"),
        "EDGE_SHM_NAME": f"vendor_replay_{os.getpid()}_{vendor}",
        "EDGE_UDS_SOCK": str(work / vendor / "ctl.sock"),
        "IEMS_UI_SOCK": str(work / vendor / "ui.sock"),
        "IEMS_NORTH_SOCK": str(work / vendor / "north.sock"),
        "IEMS_IEC104_HOST": "127.0.0.1",
        "IEMS_IEC104_PORT": "0",
        "OMNIS_BUS_0_DEV": f"tcp://127.0.0.1:{sim.port}",
        "EDGE_LICENSE_KEY": "",
    })
    log_path = work / vendor / "product.log"
    log = open(log_path, "w", encoding="utf-8")
    proc = subprocess.Popen([str(product)], stdout=log, stderr=subprocess.STDOUT, env=env)
    _CHILDREN.append(proc)
    commands, decoded, errors = [], {}, []
    try:
        if not wait_port(ua_port, proc, 20.0):
            errors.append("product did not open the OPC UA port")
        else:
            # Wait until the product has polled every register the trace polled,
            # so the first occurrence is the pre-schedule seed.
            wanted = trace_read_keys(trace)
            deadline = time.monotonic() + 8.0
            while time.monotonic() < deadline:
                reads, _ = parse_frames(sim.frame_copy())
                if wanted and wanted.issubset(reads):
                    break
                if not wanted:
                    break
                time.sleep(0.1)
            for item in trace.get("schedule", []):
                fn = item["function"]
                if item["op"] == "set":
                    res = call_method(probe, ua_port, "ua_set_function",
                                      ["VEND", fn, str(item.get("value"))])
                    commands.append({"function": fn, "value": item.get("value"),
                                     "output": res["output"], "error": res["error"]})
                    time.sleep(0.12)
                else:
                    res = call_method(probe, ua_port, "ua_get_function", ["VEND", fn])
                    decoded[fn] = {"output": res["output"],
                                   "decoded": parse_output(res["output"]),
                                   "error": res["error"]}
            time.sleep(0.4)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)
        if proc in _CHILDREN:
            _CHILDREN.remove(proc)
        log.close()
        final_regs = sim.snapshot()
        frames = sim.frame_copy()
        sim.close()

    reads, writes = parse_frames(frames)
    expected_reads, expected_writes = parse_frames(trace["frames"])

    # Restrict reads to the trace's declared read registers: v3's write
    # read-backs are adapter-internal traffic, not a product read contract.
    read_regs = declared_read_regs(trace)
    expected_reads = {k: v for k, v in expected_reads.items() if k in read_regs}
    actual_reads = {k: v for k, v in reads.items() if k in read_regs}
    # The trace's polled registers are the read contract; extra product polls
    # (registers v3 never read) are outside the comparison.
    actual_contract = {k: actual_reads[k] for k in expected_reads if k in actual_reads}

    expected_cmds = trace.get("commands", [])
    problems, classes = [], set()
    for i, cmd in enumerate(commands):
        expect = expected_cmds[i] if i < len(expected_cmds) else None
        out = parse_output(cmd["output"])
        if not out:
            problems.append(f"set {cmd['function']} no expert output")
            classes.add("expert-call")
            continue
        want = expect.get("adapter_rc") if expect else None
        if want is not None and out.get("info") != want:
            problems.append(f"set {cmd['function']} info {out.get('info')} != {want}")
            classes.add("adapter-decoded")
    for fn, got in decoded.items():
        expect = trace.get("decoded", {}).get("functions", {}).get(fn)
        out = got.get("decoded")
        if not expect or not out:
            problems.append(f"get {fn} missing output")
            classes.add("expert-call")
            continue
        want = expect.get("decoded") or {}
        got_info, want_info = out.get("info"), want.get("info")
        if got_info != want_info:
            if fn.startswith("get_") and want_info == 3:
                classes.add("v3-get-gap")
            else:
                classes.add("adapter-decoded")
            problems.append(f"get {fn} info {got_info} != {want_info}")
        elif abs(float(out.get("data", 0.0)) - float(want.get("data", 0.0))) > 0.05:
            got_data = float(out.get("data", 0.0))
            if float(want.get("data", 0.0)) == float(math.trunc(got_data)):
                classes.add("v3-float-truncation")
            else:
                classes.add("adapter-decoded")
            problems.append(f"get {fn} data {out.get('data')} != {want.get('data')}")

    def _float_truncation(actual, expected):
        if len(actual) != len(expected):
            return False
        for a, e in zip(actual, expected):
            if a[:2] != e[:2] or len(a[2]) != len(e[2]):
                return False
            for av, ev in zip(a[2], e[2]):
                if av == ev:
                    continue
                if len(e[2]) != 2:
                    return False
                af = struct.unpack(">f", struct.pack(">HH", *a[2]))[0]
                ef = struct.unpack(">f", struct.pack(">HH", *e[2]))[0]
                if abs(ef - float(math.trunc(af))) > 1e-3:
                    return False
        return True

    if writes != expected_writes:
        if _float_truncation(writes, expected_writes):
            # v3 truncates fractional float setpoints; EdgeC writes the exact value.
            classes.add("v3-float-truncation")
        elif len(writes) < len(expected_writes) and all(
                (parse_output(c["output"]) or {}).get("info") == 0 for c in commands):
            # The driver refused an out-of-range adapter value (v3 wraps it to
            # the register width); fail-closed by design.
            classes.add("write-rejected")
        else:
            classes.add("writes")
        problems.append("writes differ")

    reads_diff = None
    if actual_contract != expected_reads:
        classes.add("reads")
        problems.append("reads differ")
        reads_diff = {str(key): [expected_reads.get(key), actual_contract.get(key)]
                      for key in sorted(set(expected_reads) | set(actual_contract))
                      if expected_reads.get(key) != actual_contract.get(key)}

    if final_regs != trace.get("simulator", {}).get("registers_final"):
        classes.add("registers_final")
        problems.append("final registers differ")

    report = {
        "vendor": vendor,
        "status": "PASS" if not problems else "ISSUES",
        "classes": sorted(classes),
        "problems": problems,
        "expert_sets": commands,
        "expert_gets": decoded,
        "writes_actual": writes,
        "writes_expected": expected_writes,
        "reads_checked": len(actual_contract),
        "reads_expected": {str(k): v for k, v in sorted(expected_reads.items())},
        "reads_actual": {str(k): v for k, v in sorted(actual_contract.items())},
        "reads_diff": reads_diff,
        "registers_final": final_regs,
        "errors": errors,
        "log": str(log_path),
    }
    if errors:
        report["status"] = "BLOCKED"
    return report


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--product", required=True)
    ap.add_argument("--probe", required=True)
    ap.add_argument("--traces", required=True)
    ap.add_argument("--out", default=None)
    ap.add_argument("--vendor", action="append")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()

    trace_dir = Path(args.traces)
    out_dir = Path(args.out) if args.out else Path(tempfile.mkdtemp(prefix="edgec-vendor-product-"))
    out_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="edgec-vendor-stage-"))
    reports = []
    for path in sorted(trace_dir.glob("*.json")):
        if path.name in SKIP:
            continue
        trace = json.loads(path.read_text(encoding="utf-8"))
        if not isinstance(trace, dict) or "vendor" not in trace:
            continue
        if args.vendor and trace["vendor"] not in args.vendor:
            continue
        try:
            report = run_one(trace, Path(args.product), Path(args.probe), work)
        except Exception as exc:  # keep going: one vendor must not stop the matrix
            report = {"vendor": trace.get("vendor", path.stem), "status": "BLOCKED",
                      "classes": ["harness-error"], "problems": [f"{type(exc).__name__}: {exc}"],
                      "errors": [str(exc)]}
        (out_dir / f"{report['vendor']}.json").write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        reports.append(report)
        print(f"{report['vendor']:20s} {report['status']:8s} "
              f"{','.join(report.get('classes', []))}")

    counts = {"PASS": 0, "ISSUES": 0, "BLOCKED": 0}
    for r in reports:
        counts[r["status"]] += 1
    summary = {"provenance": "edgec-product/simulator",
               "trace_dir": str(trace_dir), "pass": counts["PASS"],
               "issues": counts["ISSUES"], "blocked": counts["BLOCKED"],
               "vendors": reports}
    (out_dir / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"PASS {counts['PASS']} / ISSUES {counts['ISSUES']} / BLOCKED {counts['BLOCKED']}")
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 0 if counts["BLOCKED"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
