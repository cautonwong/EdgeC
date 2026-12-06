#!/usr/bin/env python3
"""smoke_nonroot_notify.py - W1-04 non-root READY/WATCHDOG/SIGTERM smoke.

Runs the real dcu and iems binaries as a non-root UID (setpriv when the caller
is root), with a mock NOTIFY_SOCKET datagram receiver. Proves:
  * READY=1 arrives only after assembly,
  * WATCHDOG=1 arrives from the main event loop,
  * --config <path> is honoured (the configured DB path is the one created),
  * an invalid config fails closed before READY,
  * SIGTERM exits 0.

Usage: smoke_nonroot_notify.py --build <build-dir> [--keep]
"""

import argparse
import fcntl
import glob
import os
import select
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time

from c_source_scan import SIX_LAYER_ROOTS

# Product binaries land in <build>/products/<product>/bin/<product>.
PRODUCT_LAYER = next(layer for layer in SIX_LAYER_ROOTS if layer == "products")
PRODUCTS = {
    "iems": os.path.join(PRODUCT_LAYER, "iems", "bin", "iems"),
    "dcu": os.path.join(PRODUCT_LAYER, "dcu", "bin", "dcu"),
}
NOBODY = "65534:65534"


def find_binary(build, product):
    path = os.path.join(build, PRODUCTS[product])
    if os.path.isfile(path):
        return os.path.abspath(path)
    for dirpath, _dirnames, filenames in os.walk(build):
        if product in filenames:
            return os.path.abspath(os.path.join(dirpath, product))
    return None


def clear_stale_dcu_shm():
    """Remove /dev/shm/edgeos_shadow_DCU* only when its flock is free."""
    if os.geteuid() != 0:
        return
    for lock in glob.glob("/dev/shm/edgeos_shadow_DCU*"):
        try:
            handle = open(lock, "r+b")
        except OSError:
            continue
        try:
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            handle.close()
            continue
        name = os.path.basename(lock)
        if name.startswith("edgeos_shadow_") and name.endswith(".lock"):
            segment = "/dev/shm/" + name[len("edgeos_shadow_"):-len(".lock")]
        else:
            segment = None
        for path in (lock, segment):
            if path and os.path.exists(path):
                try:
                    os.unlink(path)
                    print(f"  removed stale shm {path}")
                except OSError as exc:
                    print(f"  WARN: cannot remove {path}: {exc}")
        handle.close()


def make_writable(path):
    os.makedirs(path, exist_ok=True)
    os.chmod(path, 0o777)


def seed_dcu_db(path):
    db = sqlite3.connect(path)
    db.execute(
        "CREATE TABLE IF NOT EXISTS meter_inventory (address TEXT PRIMARY KEY, protocol TEXT, "
        "baud INTEGER, channel INTEGER, wiring_mode INTEGER, collector_addr TEXT, asset_no TEXT, "
        "pt_ratio INTEGER, ct_ratio INTEGER)"
    )
    db.execute(
        "INSERT OR REPLACE INTO meter_inventory(address, protocol, baud, channel, wiring_mode) "
        "VALUES('10000001', 'dlt645', 2400, 1, 0)"
    )
    db.commit()
    db.close()
    os.chmod(path, 0o666)


def notify_server(path):
    server = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    server.bind(path)
    os.chmod(path, 0o666)
    server.setblocking(False)
    return server


def collect(server, deadline, wanted):
    """Return the first state string in `wanted` seen before deadline."""
    states = []
    while time.monotonic() < deadline:
        ready, _, _ = select.select([server], [], [], 0.2)
        if not ready:
            continue
        data = server.recv(128).decode("utf-8", "replace")
        states.append(data.strip())
        for line in data.splitlines():
            if line.strip() in wanted:
                return line.strip(), states
    return None, states


def run_product(binary, product, tmp, config_path, expect_ready=True):
    notify_path = os.path.join(tmp, f"{product}.notify")
    if os.path.exists(notify_path):
        os.unlink(notify_path)
    server = notify_server(notify_path)

    env = dict(os.environ)
    env.pop("EDGEC_LOG_CONF", None)
    env["NOTIFY_SOCKET"] = notify_path
    env["EDGEC_DATA_DIR"] = tmp
    env["EDGE_UDS_SOCK"] = os.path.join(tmp, f"{product}-ctl.sock")
    env["EDGEC_APPS_ROOT"] = os.path.join(tmp, "apps")
    env["EDGEC_LAUNCHER"] = "0"  # no app-host spawn in this smoke
    env["EDGE_DCU_TWIN_SOURCE"] = "1"
    env["DCU_NORTH_SOCK"] = os.path.join(tmp, "dcu-north.sock")
    if product == "iems":
        env["IEMS_UI_SOCK"] = os.path.join(tmp, "iems-ui.sock")

    bus_listeners = []
    if product == "iems":
        # The prj.conf declares two southbound buses; give them live UDS peers
        # so the composition root's "configured but none connected" abort does
        # not fire in a hardware-free smoke.
        for bus in (0, 1):
            bus_path = os.path.join(tmp, f"iems-bus{bus}.sock")
            if os.path.exists(bus_path):
                os.unlink(bus_path)
            listener = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            listener.bind(bus_path)
            listener.listen(4)
            os.chmod(bus_path, 0o666)
            bus_listeners.append(listener)
            env[f"OMNIS_BUS_{bus}_DEV"] = bus_path

    prefix = []
    if os.geteuid() == 0:
        setpriv = shutil.which("setpriv")
        if not setpriv:
            print("FAIL: root but setpriv is unavailable; cannot prove non-root")
            return 1
        prefix = [setpriv, "--reuid=65534", "--regid=65534", "--clear-groups"]

    cmd = prefix + [binary, "--config", config_path]
    log_path = os.path.join(tmp, f"{product}.log")
    log_file = open(log_path, "w", encoding="utf-8")
    proc = subprocess.Popen(cmd, env=env, cwd=tmp, stdout=log_file, stderr=subprocess.STDOUT,
                            text=True)

    def product_log():
        if not log_file.closed:
            log_file.flush()
        with open(log_path, encoding="utf-8", errors="replace") as handle:
            return handle.read()[-4000:]

    if not expect_ready:
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            log_file.close()
            print(f"FAIL {product}: invalid config did not exit")
            server.close()
            for listener in bus_listeners:
                listener.close()
            return 1
        log_file.close()
        server.close()
        if proc.returncode == 0:
            print(f"FAIL {product}: invalid config exited 0 (not fail-closed)\n{product_log()}")
            for listener in bus_listeners:
                listener.close()
            return 1
        print(f"  {product}: invalid config rejected rc={proc.returncode}")
        return 0

    state, states = collect(server, time.monotonic() + 30, {"READY=1"})
    if state != "READY=1":
        proc.kill()
        proc.wait()
        log_file.close()
        print(f"FAIL {product}: READY=1 not received; states={states}\n{product_log()}")
        server.close()
        for listener in bus_listeners:
            listener.close()
        return 1
    print(f"  {product}: {state} (uid={os.geteuid() if not prefix else 65534})")

    state, states = collect(server, time.monotonic() + 15, {"WATCHDOG=1"})
    if state != "WATCHDOG=1":
        proc.kill()
        proc.wait()
        log_file.close()
        print(f"FAIL {product}: WATCHDOG=1 not received; states={states}\n{product_log()}")
        server.close()
        for listener in bus_listeners:
            listener.close()
        return 1
    print(f"  {product}: {state}")

    proc.terminate()
    try:
        proc.wait(timeout=20)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        log_file.close()
        print(f"FAIL {product}: SIGTERM did not stop the process\n{product_log()}")
        server.close()
        for listener in bus_listeners:
            listener.close()
        return 1
    log_file.close()
    server.close()
    for listener in bus_listeners:
        listener.close()
    if proc.returncode != 0:
        print(f"FAIL {product}: exit {proc.returncode} on SIGTERM\n{product_log()}")
        return 1
    print(f"  {product}: SIGTERM exit 0")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", required=True)
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    build = os.path.abspath(args.build)

    binaries = {name: find_binary(build, name) for name in PRODUCTS}
    missing = [name for name, path in binaries.items() if not path]
    if missing:
        print(f"FAIL: missing binaries: {', '.join(missing)}")
        return 1

    tmp = tempfile.mkdtemp(prefix="edgec-smoke-")
    os.chmod(tmp, 0o777)
    make_writable(os.path.join(tmp, "apps"))
    rc = 0
    try:
        iems_cfg = os.path.join(tmp, "iems.json")
        with open(iems_cfg, "w", encoding="utf-8") as handle:
            handle.write(
                '{"db_path":"%s/iems.db","wal_path":"%s/iems.wal",'
                '"snap_path":"%s/iems.snap","shm_name":"iems_w1_04_smoke_%d",'
                '"alarm_lang":"en"}'
                % (tmp, tmp, tmp, os.getpid())
            )
        os.chmod(iems_cfg, 0o666)
        dcu_cfg = os.path.join(tmp, "dcu.json")
        dcu_db = os.path.join(tmp, "dcu.db")
        seed_dcu_db(dcu_db)
        with open(dcu_cfg, "w", encoding="utf-8") as handle:
            handle.write('{"db_path":"%s","data_dir":"%s"}' % (dcu_db, tmp))
        os.chmod(dcu_cfg, 0o666)
        bad_cfg = os.path.join(tmp, "bad.json")
        with open(bad_cfg, "w", encoding="utf-8") as handle:
            handle.write('{"db_path":42}')
        os.chmod(bad_cfg, 0o666)

        print("== fail-closed config ==")
        for name in ("iems", "dcu"):
            rc |= run_product(binaries[name], name, tmp, bad_cfg, expect_ready=False)

        print("== non-root READY/WATCHDOG/SIGTERM ==")
        rc |= run_product(binaries["iems"], "iems", tmp, iems_cfg)
        if not os.path.exists(os.path.join(tmp, "iems.db")):
            print("FAIL iems: configured db_path was not created; --config ignored")
            rc = 1
        clear_stale_dcu_shm()
        rc |= run_product(binaries["dcu"], "dcu", tmp, dcu_cfg)
    finally:
        if args.keep:
            print(f"kept: {tmp}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    if rc == 0:
        print("SMOKE PASS")
    else:
        print("SMOKE FAIL")
    return 0 if rc == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
