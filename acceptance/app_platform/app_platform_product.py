"""app_platform 产品壳:一次拉起一个产品(iems 或 dcu),供 test-platform 驱动。

产品平台是同一套共享组件;这个壳只负责:
  ① 生成 Ed25519 包签名密钥、设备主密钥,打包 A/B/错误剖面/ABI2/配额样例
  ② 为 dcu provision 一份最小表档案(否则聚合根拒绝启动)
  ③ listen 127.0.0.1:${PORT}(平台就绪探针),再拉起产品(带管理面/应用平台 env)
  ④ 把路径写进 <run>/app_platform.json,用例按同一份事实源驱动 appctl
"""
import argparse
import json
import os
import hashlib
import secrets
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]


def build_root() -> Path:
    explicit = os.environ.get("EDGEC_BUILD_DIR")
    return Path(explicit) if explicit else REPO / "build"


def run_dir() -> Path:
    explicit = os.environ.get("IEMS_RUN_DIR") or os.environ.get("DCU_RUN_DIR")
    return Path(explicit) if explicit else Path("/tmp/edgec-app-platform-run")


def write_json(path: Path, payload) -> None:
    tmp = Path(str(path) + ".tmp")
    tmp.write_text(json.dumps(payload, sort_keys=True), encoding="utf-8")
    os.replace(tmp, path)


def provision_dcu(db_path: Path) -> None:
    conn = sqlite3.connect(db_path)
    cur = conn.cursor()
    cur.execute(
        """CREATE TABLE IF NOT EXISTS meter_inventory (
               address TEXT PRIMARY KEY, protocol TEXT, baud INTEGER, channel INTEGER,
               wiring_mode INTEGER, collector_addr TEXT, asset_no TEXT,
               pt_ratio INTEGER, ct_ratio INTEGER)"""
    )
    addr = "000000000001"
    cur.execute(
        "INSERT OR REPLACE INTO meter_inventory VALUES (?,?,?,?,?,?,?,?,?)",
        (addr, "DLT645", 2400, 22, 1, "123456789012", addr, 1, 1),
    )
    conn.commit()
    conn.close()


def _raw_eapp(manifest: bytes, wasm: bytes, seed_path: Path, out: Path) -> None:
    """Build a signed .eapp the pack CLI refuses to emit (abi 2 negative case).

    The signature covers every byte before the signature; key_id is SHA-256 of
    the raw public key. OpenSSL signs the Ed25519 PKCS#8 key derived from the
    pack seed.
    """
    seed = bytes.fromhex(seed_path.read_text().strip())
    pub = bytes.fromhex((seed_path.parent / "edgec-eapp.pub").read_text().strip())
    pkcs8 = bytes.fromhex("302e020100300506032b657004220420") + seed
    key_der = out.parent / "ed25519.der"
    key_der.write_bytes(pkcs8)
    prefix = (b"EDGEAPP1\n" + hashlib.sha256(pub).digest() +
              len(manifest).to_bytes(4, "little") + manifest +
              len(wasm).to_bytes(4, "little") + wasm +
              (64).to_bytes(4, "little"))
    payload = out.parent / "unsigned.bin"
    payload.write_bytes(prefix)
    signature = subprocess.run(
        ["openssl", "pkeyutl", "-sign", "-rawin", "-keyform", "DER",
         "-inkey", str(key_der), "-in", str(payload)],
        check=True, capture_output=True).stdout
    assert len(signature) == 64, len(signature)
    out.write_bytes(prefix + signature)


def pack_binaries(root: Path, run: Path, product: str) -> dict:
    pack = root / "tools/edgeos-pack/edgeos-pack"
    probe = REPO / "tests/fixtures/abi_probe.wasm"
    for path in (pack, probe):
        if not path.exists():
            raise SystemExit(f"missing {path}")
    keys = run / "keys"
    keys.mkdir(parents=True, exist_ok=True)
    subprocess.run([str(pack), "keygen", "--out-dir", str(keys)], check=True,
                   capture_output=True)
    (run / "device.key").write_bytes(secrets.token_bytes(32))
    os.chmod(run / "device.key", 0o600)
    other = "iems@1" if product == "dcu" else "dcu@1"

    def manifest(app_id: str, products=None, abi=1, storage_kb=16) -> dict:
        body = {
            "abi": abi,
            "id": app_id,
            "version": "1.0.0",
            "language": "c",
            "execution_profile": "wasm",
            "entry": "app.wasm",
            "limits": {"heapKb": 64, "storageKb": storage_kb, "cpuMsPerSec": 50,
                       "callsPerSec": 100, "publishPerSec": 10, "pidsMax": 4},
            "capabilities": {"tags": {"read": ["U_A"], "write": []},
                             "points": {"publish": [f"app.{app_id}.value"]}},
            "contributes": {"telemetry": {"points": [
                {"name": "value", "type": "number", "unit": "V",
                 "contractVersion": 1}]}},
        }
        if products:
            body["products"] = products
        return body

    packages = {}
    for name, app_id, products, abi in (
        ("alpha", "app-alpha", [f"{product}@1"], 1),
        ("beta", "app-beta", [f"{product}@1"], 1),
        ("wrong", "app-wrong", [other], 1),
    ):
        mpath = run / f"manifest-{name}.json"
        write_json(mpath, manifest(app_id, products, abi))
        out = run / f"{name}.eapp"
        subprocess.run(
            [str(pack), "build", "--manifest", str(mpath), "--wasm", str(probe),
             "--seed", str(keys / "edgec-eapp.seed"), "--out", str(out)],
            check=True, capture_output=True)
        packages[name] = str(out)
    abi2_manifest = json.dumps(manifest("app-abi2", [f"{product}@1"], 2)).encode()
    abi2 = run / "abi2.eapp"
    _raw_eapp(abi2_manifest, probe.read_bytes(), keys / "edgec-eapp.seed", abi2)
    packages["abi2"] = str(abi2)
    pub = (keys / "edgec-eapp.pub").read_text().strip()
    (run / "keyring").write_text(f"acme 2 1 {pub}\n", encoding="utf-8")
    return {"packages": packages, "pubkey": str(keys / "edgec-eapp.pub")}


def start_buses(run: Path) -> list[socket.socket]:
    """Accept iems's southbound bus connections; the app-platform cases do not
    read the bus, they only need the product to finish its boot contract."""
    sockets = []
    for idx in (0, 1):
        path = run / f"vbus{idx}.sock"
        try:
            path.unlink()
        except FileNotFoundError:
            pass
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.bind(str(path))
        sock.listen(4)
        sock.settimeout(0.2)
        sockets.append(sock)

    def accept_loop():
        while True:
            for sock in sockets:
                try:
                    conn, _ = sock.accept()
                    # Hold the connection open; the product only checks liveness.
                    conn.settimeout(None)
                except socket.timeout:
                    continue
                except OSError:
                    return

    threading.Thread(target=accept_loop, daemon=True).start()
    return sockets


def start_product(product: str, run: Path) -> subprocess.Popen:
    root = build_root()
    binary = root / "products" / product / "bin" / product
    if not binary.exists():
        raise SystemExit(f"missing product binary {binary}")
    db = run / "app.db"
    for suffix in ("", "-wal", "-shm"):
        p = Path(str(db) + suffix)
        if p.exists():
            p.unlink()
    env = {k: v for k, v in os.environ.items()}
    env.update(
        EDGE_DB_PATH=str(db),
        EDGE_UDS_SOCK=str(run / "appctl.sock"),
        EDGEC_APPCTL_SOCK=str(run / "appctl.sock"),
        EDGE_APPS_DIR=str(run / "apps"),
        EDGEC_APPS_ROOT=str(run / "apps"),
        EDGEC_REGISTRY_DIR=str(run / "registry"),
        EDGEC_PACKAGE_KEYRING_FILE=str(run / "keyring"),
        EDGEC_DEVICE_KEY_PATH=str(run / "device.key"),
        EDGEC_APP_HOST_PATH=str(root / "targets/app-host/app-host"),
        EDGEC_LAUNCHER="0",
        EDGEC_LAUNCHER_REQUIRE_ISOLATION="0",
        EDGEC_APP_RESTART_DELAY_MS="20",
        EDGEC_RECONCILE_INTERVAL_MS="300",
        EDGEC_APP_BOOT_RESTORE="1",
        EDGEC_TIME_SYNC_FILE=str(run / "time_sync"),
        EDGE_SHM_NAME=f"edgec_appplat_{os.getpid()}",
        EDGEC_DATA_DIR=str(run),
        DCU_DEMO_MODE="1",
        OMNIS_BUS_0_DEV=str(run / "vbus0.sock"),
        OMNIS_BUS_1_DEV=str(run / "vbus1.sock"),
    )
    (run / "apps").mkdir(exist_ok=True)
    (run / "registry").mkdir(exist_ok=True)
    (run / "time_sync").write_text(f"{int(time.time())}\n", encoding="utf-8")
    if product == "iems":
        start_buses(run)
    if product == "dcu":
        provision_dcu(db)
    log = open(run / "product.log", "ab", buffering=0)
    proc = subprocess.Popen([str(binary)], env=env, cwd=str(run), stdout=log,
                            stderr=subprocess.STDOUT)
    (run / "product.pid").write_text(str(proc.pid), encoding="utf-8")
    return proc


def serve_port(port: int, ready: threading.Event, stop: threading.Event) -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("127.0.0.1", port))
    sock.listen(8)
    sock.settimeout(0.2)
    ready.set()

    def loop() -> None:
        while not stop.is_set():
            try:
                conn, _ = sock.accept()
                conn.close()
            except socket.timeout:
                continue
            except OSError:
                break
        sock.close()

    threading.Thread(target=loop, daemon=True).start()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--product", choices=("iems", "dcu"), required=True)
    parser.add_argument("--port", type=int, required=True)
    args = parser.parse_args()
    run = run_dir()
    run.mkdir(parents=True, exist_ok=True)
    root = build_root()
    info = {
        "product": args.product,
        "run_dir": str(run),
        "db": str(run / "app.db"),
        "sock": str(run / "appctl.sock"),
        "appctl": str(root / "tools/appctl/appctl"),
        "apps_root": str(run / "apps"),
        "product_pid_file": str(run / "product.pid"),
    }
    info.update(pack_binaries(root, run, args.product))
    write_json(run / "app_platform.json", info)

    ready = threading.Event()
    stop = threading.Event()
    serve_port(args.port, ready, stop)
    ready.wait(5)
    proc = start_product(args.product, run)

    state = {"signum": 0}

    def on_signal(signum, _frame):
        state["signum"] = signum
        try:
            proc.terminate()
        except ProcessLookupError:
            pass

    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    kill_at = None
    while proc.poll() is None:
        if state["signum"] and kill_at is None:
            kill_at = time.monotonic() + 3
        if kill_at is not None and time.monotonic() > kill_at:
            proc.kill()
            break
        time.sleep(0.1)
    stop.set()
    write_json(run / "product_exit.json", {"code": proc.poll()})
    while not state["signum"]:
        time.sleep(0.2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
