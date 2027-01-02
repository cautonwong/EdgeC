#!/usr/bin/env python3
"""End-to-end check of the app platform on the real product process.

Installs a signed `.eapp` through appctl, kills the app-host child up to the
fault cap, checks isolation, manual start, snapshot generation and boot
reactivation. Exits non-zero on the first failed step and prints the iems log.
"""

import argparse
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

RESTART_CAP = 5
APP_ID = "abi-probe"
LAUNCHER_PID = None


class Failure(RuntimeError):
    pass


def appctl_json(appctl, sock, *args):
    proc = subprocess.run(
        [str(appctl), *args, "--sock", sock],
        capture_output=True,
        text=True,
        timeout=10,
    )
    body = proc.stdout.strip()
    try:
        payload = json.loads(body)
    except json.JSONDecodeError:
        raise Failure(f"appctl {' '.join(args)} returned non-json: {body or proc.stderr}")
    if proc.returncode != 0:
        raise Failure(f"appctl {' '.join(args)} failed: {body}")
    # W1-03 canonical envelope: the CLI prints the transport wrapper, callers
    # want the product payload.
    if isinstance(payload, dict) and "data" in payload and "request_id" in payload:
        return payload["data"]
    return payload


def wait_for(predicate, timeout, what):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        try:
            value = predicate()
        except (Failure, OSError, ValueError) as exc:
            last = exc
            value = None
        if value:
            return value
        time.sleep(0.05)
    raise Failure(f"timed out waiting for {what}: {last}")


def app_host_status(pid, key):
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith(key):
            return line.split()[1]
    raise Failure(f"no {key} for {pid}")


def app_host_uid(pid):
    return int(app_host_status(pid, "Uid:"))


def proc_children(pid, proc_root=Path("/proc")):
    """Direct child PIDs of *pid*, across every thread of the parent.

    Linux records children per task, so a multi-threaded parent that forks
    from a non-leader thread lists the child under that thread. Missing
    entries (a process exiting mid-walk) are skipped instead of aborting.
    """
    children = []
    task_dir = proc_root / str(pid) / "task"
    try:
        tids = list(task_dir.iterdir())
    except OSError:
        return children
    for tid_dir in tids:
        try:
            text = (tid_dir / "children").read_text()
        except OSError:
            continue
        for token in text.split():
            try:
                children.append(int(token))
            except ValueError:
                continue
    return children


def app_host_children(iems_pid, proc_root=None):
    """app-host PIDs anywhere below the product *or* the launcher service.

    #652 moved privileged spawning into edgeos-launcher-helper: the launcher
    forks the helper, and the helper forks app-host, so app-host is a
    grandchild. Walk all descendants (not just direct children) with a visited
    set against cycles and tolerate processes vanishing mid-walk; still only
    accept PIDs whose cmdline names app-host.
    """
    if proc_root is None:
        proc_root = Path("/proc")
    roots = [pid for pid in (iems_pid, LAUNCHER_PID) if pid]
    seen = set(roots)
    queue = list(roots)
    pids = []
    while queue:
        parent = queue.pop(0)
        for child in proc_children(parent, proc_root):
            if child in seen:
                continue
            seen.add(child)
            queue.append(child)
            try:
                cmdline = (proc_root / str(child) / "cmdline").read_bytes().replace(b"\0", b" ")
            except OSError:
                continue
            if b"app-host" in cmdline:
                pids.append(child)
    return pids


def _make_fake_proc(proc_root, pid, cmdline, children=(), threads=None):
    task_dir = proc_root / str(pid) / "task"
    task_dir.mkdir(parents=True, exist_ok=True)
    for tid in (threads or [pid]):
        tdir = task_dir / str(tid)
        tdir.mkdir(parents=True, exist_ok=True)
        (tdir / "children").write_text(" ".join(str(c) for c in children))
    if cmdline is not None:
        (proc_root / str(pid) / "cmdline").write_bytes(
            b"\0".join(part.encode() for part in cmdline.split()) + b"\0"
        )


def run_selftest():
    """Replay descendant discovery against a fake procfs tree."""
    global LAUNCHER_PID
    saved_launcher = LAUNCHER_PID
    try:
        with tempfile.TemporaryDirectory(prefix="edgeos-e2e-proc-") as tmp:
            proc = Path(tmp) / "proc"
            # Direct child (pre-#652 shape); 555 is a vanished process.
            _make_fake_proc(proc, 100, "iems", children=[200, 555])
            _make_fake_proc(proc, 200, "app-host --direct")
            # Post-#652 topology: launcher -> helper -> app-host, with a bogus
            # back-edge forming a cycle and a child forked by a helper thread.
            _make_fake_proc(proc, 1000, "edgeos-launcher", children=[1100])
            _make_fake_proc(proc, 1100, "edgeos-launcher-helper",
                            children=[1000, 1200, 1201])
            (proc / "1100" / "task" / "1101").mkdir()
            (proc / "1100" / "task" / "1101" / "children").write_text("1202")
            _make_fake_proc(proc, 1200, "/opt/apps/abi-probe/app-host --sandbox")
            _make_fake_proc(proc, 1201, "not-the-app")
            _make_fake_proc(proc, 1202, "app-host --threaded")
            # Unrelated process must never be matched.
            _make_fake_proc(proc, 1500, "app-host --orphan")
            # Roots with no app-host at all.
            _make_fake_proc(proc, 900, "iems", children=[901])
            _make_fake_proc(proc, 901, "other")
            _make_fake_proc(proc, 1600, "edgeos-launcher", children=[1700])
            _make_fake_proc(proc, 1700, "edgeos-launcher-helper", children=[1701])
            _make_fake_proc(proc, 1701, "other")

            LAUNCHER_PID = 0
            assert app_host_children(100, proc) == [200], app_host_children(100, proc)
            LAUNCHER_PID = 1000
            got = sorted(app_host_children(900, proc))
            assert got == [1200, 1202], got
            LAUNCHER_PID = 1600
            assert app_host_children(900, proc) == [], app_host_children(900, proc)
        return 0
    finally:
        LAUNCHER_PID = saved_launcher


class BusSockets:
    def __init__(self, paths):
        self.sockets = []
        self.connections = []
        self.stop = False
        for path in paths:
            sock = socket.socket(socket.AF_UNIX)
            sock.bind(str(path))
            sock.listen(4)
            sock.settimeout(0.05)
            self.sockets.append(sock)
        self.thread = threading.Thread(target=self._accept, daemon=True)
        self.thread.start()

    def _accept(self):
        while not self.stop:
            for sock in self.sockets:
                try:
                    conn, _ = sock.accept()
                    self.connections.append(conn)
                except socket.timeout:
                    pass

    def close(self):
        self.stop = True
        self.thread.join(timeout=1)
        for conn in self.connections:
            conn.close()
        for sock in self.sockets:
            sock.close()


def preflight_skip_reason():
    """Privileged-sandbox prerequisites, or None when the E2E can really run.

    The production iems binary requires launcher isolation (the
    EDGEC_LAUNCHER_REQUIRE_ISOLATION env bypass is compiled out), so the
    launcher must be able to delegate a cgroup v2 subtree and drop to the
    sandbox uid. CI runs this suite under sudo on a host with a writable
    cgroup root; a container/sandbox cell with a read-only /sys/fs/cgroup
    (or a non-root caller) cannot pass no matter what the code does, and
    previously burned the full install timeout before failing with an
    opaque "launcher rejected: -6". Report a CTest skip (77) with the
    reason instead. EDGEC_E2E_FORCE=1 bypasses the probe for debugging.
    """
    if os.environ.get("EDGEC_E2E_FORCE") == "1":
        return None
    if os.geteuid() != 0:
        return f"needs root for edgeos-launcher sandbox uid drop (euid={os.geteuid()}); CI runs it under sudo"
    cgroup_root = Path(os.environ.get("EDGEC_CGROUP_ROOT", "/sys/fs/cgroup"))
    # mkdir alone is not proof: masked/sandbox cgroup roots accept child
    # dirs but expose no controllers, and writing cgroup.subtree_control
    # then fails ENOENT inside the launcher. Require the controllers the
    # launcher enables (+memory +pids +cpu) to actually be delegated.
    try:
        controllers = (cgroup_root / "cgroup.controllers").read_text().split()
    except OSError as exc:
        return f"cgroup root {cgroup_root} unreadable ({exc}); launcher isolation cannot be set up here"
    missing = [c for c in ("memory", "pids", "cpu") if c not in controllers]
    if missing:
        return (f"cgroup root {cgroup_root} delegates no {','.join(missing)} controller "
                f"(controllers={controllers or 'none'}); launcher isolation cannot be set up here")
    probe = cgroup_root / f".edgec-e2e-probe-{os.getpid()}"
    try:
        probe.mkdir()
    except OSError as exc:
        return f"cgroup root {cgroup_root} is not delegable ({exc}); launcher isolation cannot be set up here"
    try:
        probe.rmdir()
    except OSError:
        pass
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default="build")
    parser.add_argument("--keep", action="store_true")
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return run_selftest()

    skip = preflight_skip_reason()
    if skip:
        print(f"SKIP: app_platform_e2e {skip}")
        return 77  # CTest SKIP_RETURN_CODE

    repo = Path(__file__).resolve().parents[2]
    build = Path(args.build).resolve()
    iems = build / "products/iems/bin/iems"
    appctl = build / "tools/appctl/appctl"
    pack = build / "tools/edgeos-pack/edgeos-pack"
    app_host = build / "targets/app-host/app-host"
    launcher = build / "targets/edgeos-launcher/edgeos-launcher"
    probe = repo / "tests/fixtures/abi_probe.wasm"
    for path in (iems, appctl, pack, app_host, launcher, probe):
        if not path.exists():
            raise Failure(f"missing {path}")

    root = Path(tempfile.mkdtemp(prefix="edgeos-e2e-"))
    log_path = root / "iems.log"
    log = open(log_path, "ab", buffering=0)
    bus = None
    proc = None
    shm_name = f"edgeos_e2e_{os.getpid()}"

    def start_iems(extra=None):
        env = os.environ.copy()
        env.update(extra or {})
        env.update(
            EDGE_DB_PATH=str(root / "iems.db"),
            EDGE_SHM_NAME=shm_name,
            EDGEC_APPCTL_SOCK=str(root / "appctl.sock"),
            EDGE_UDS_SOCK=str(root / "appctl.sock"),
            EDGE_APPS_DIR=str(root / "apps"),
            EDGEC_REGISTRY_DIR=str(root / "registry"),
            OMNIS_BUS_0_DEV=str(root / "vbus0.sock"),
            OMNIS_BUS_1_DEV=str(root / "vbus1.sock"),
            EDGEC_APP_HOST_PATH=str(app_host),
            EDGEC_LAUNCHER_SOCKET=str(root / "launcher.sock"),
            EDGEC_LAUNCHER_REQUIRE_ISOLATION="0",
            EDGEC_APPS_ROOT=str(root / "apps"),
            EDGEC_PACKAGE_KEYRING_FILE=str(root / "keyring"),
            EDGEC_APP_RESTART_DELAY_MS="20",
            EDGEC_RECONCILE_INTERVAL_MS="300",
            EDGEC_TIME_SYNC_FILE=str(root / "time_sync"),
        )
        command = [str(iems)]
        # stdbuf injects libstdbuf via LD_PRELOAD, which displaces the ASan
        # runtime and aborts the instrumented binary.
        if shutil.which("stdbuf") and not os.environ.get("ASAN_OPTIONS"):
            command = ["stdbuf", "-oL", "-eL"] + command
        return subprocess.Popen(
            command, stdout=log, stderr=subprocess.STDOUT, env=env
        )

    def stop_iems(process):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)

    def installed():
        apps = appctl_json(appctl, str(root / "appctl.sock"), "list")
        return apps[0] if apps else None

    try:
        (root / "apps").mkdir()
        (root / "registry").mkdir()
        (root / "keys").mkdir()
        os.chmod(root, 0o711)
        subprocess.run(
            [str(pack), "keygen", "--out-dir", str(root / "keys_b")],
            check=True,
            capture_output=True,
            text=True,
        )
        subprocess.run(
            [str(pack), "keygen", "--out-dir", str(root / "keys")],
            check=True,
            capture_output=True,
            text=True,
        )
        manifest = root / "manifest.json"
        manifest.write_text(
            json.dumps(
                {
                    "abi": 1,
                    "id": APP_ID,
                    "version": "1.0.0",
                    "language": "c",
                    "execution_profile": "wasm",
                    "entry": "app.wasm",
                    "limits": {
                        "heapKb": 64,
                        "cpuMsPerSec": 50,
                        "callsPerSec": 100,
                        "publishPerSec": 10,
                        "pidsMax": 4,
                    },
                    "settings": {
                        "schemaVersion": 1,
                        "fields": {
                            "level": {
                                "type": "integer",
                                "default": 5,
                                "minimum": 0,
                                "maximum": 10,
                            },
                            "threshold": {"type": "number", "default": 100.0},
                            "ro": {"type": "string", "readonly": True, "default": "fixed"},
                        },
                    },
                }
            )
        )
        package = root / "abi-probe.eapp"
        subprocess.run(
            [
                str(pack),
                "build",
                "--manifest",
                str(manifest),
                "--wasm",
                str(probe),
                "--seed",
                str(root / "keys/edgec-eapp.seed"),
                "--out",
                str(package),
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        pub_a = (root / "keys/edgec-eapp.pub").read_text().strip()
        # Only acme is in the product trust anchor; package_b is signed by
        # keys_b (never in the keyring) so it must be rejected as unknown_key.
        (root / "keyring").write_text(f"acme 2 1 {pub_a}\n")
        manifest_v2 = json.loads(manifest.read_text())
        manifest_v2["version"] = "1.1.0"
        manifest_v2_path = root / "manifest-v2.json"
        manifest_v2_path.write_text(json.dumps(manifest_v2))
        package_v2 = root / "abi-probe-v2.eapp"
        subprocess.run(
            [
                str(pack),
                "build",
                "--manifest",
                str(manifest_v2_path),
                "--wasm",
                str(probe),
                "--seed",
                str(root / "keys/edgec-eapp.seed"),
                "--out",
                str(package_v2),
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        package_b = root / "abi-probe-b.eapp"
        subprocess.run(
            [
                str(pack),
                "build",
                "--manifest",
                str(manifest),
                "--wasm",
                str(probe),
                "--seed",
                str(root / "keys_b/edgec-eapp.seed"),
                "--out",
                str(package_b),
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        subprocess.run(
            [str(pack), "verify", "--package", str(package),
             "--pubkey", str(root / "keys/edgec-eapp.pub")],
            check=True,
            capture_output=True,
            text=True,
        )

        # The real edgeos-launcher is the sandbox path under test: app-host is
        # its child, runs as the sandbox uid and keeps no_new_privs/caps=0.
        global LAUNCHER_PID
        launcher_sock = root / "launcher.sock"
        launcher_log = open(root / "launcher.log", "ab", buffering=0)
        launcher_proc = subprocess.Popen(
            [str(launcher), "--socket", str(launcher_sock),
             "--pubkey", str(root / "keys/edgec-eapp.pub"),
             "--apps-root", str(root / "apps"),
             "--allowed-uid", str(os.geteuid())],
            stdout=launcher_log, stderr=subprocess.STDOUT)
        LAUNCHER_PID = launcher_proc.pid
        wait_for(lambda: launcher_sock.exists(), 10, "launcher socket")

        bus = BusSockets([root / "vbus0.sock", root / "vbus1.sock"])
        # Crash-consistency: the product dies after the package write and
        # before the registry commit. A restart must show no half-installed app.
        proc = start_iems({"EDGEC_TEST_CRASH_AFTER_PACKAGE_WRITE": "1"})
        wait_for(lambda: (root / "appctl.sock").exists(), 10, "appctl socket")
        wait_for(lambda: appctl_json(appctl, str(root / "appctl.sock"), "status"), 10, "status")
        (root / "time_sync").write_text(f"{int(time.time())}\n")
        wait_for(
            lambda: appctl_json(appctl, str(root / "appctl.sock"), "time")["state"] == "trusted",
            10,
            "time sync reporter",
        )
        try:
            subprocess.run(
                [str(appctl), "install", str(package), "--key",
                 str(root / "keys/edgec-eapp.pub"), "--sock", str(root / "appctl.sock")],
                capture_output=True,
                text=True,
                timeout=10,
            )
        except subprocess.SubprocessError:
            pass
        wait_for(lambda: proc.poll() is not None, 10, "crash after package write")
        stop_iems(proc)
        proc = start_iems()
        wait_for(lambda: (root / "appctl.sock").exists(), 10, "appctl socket")
        wait_for(lambda: appctl_json(appctl, str(root / "appctl.sock"), "status"), 10, "status")
        if installed():
            raise Failure("crash left a registry row before the commit")
        wait_for(
            lambda: appctl_json(appctl, str(root / "appctl.sock"), "time")["state"] == "trusted",
            10,
            "trusted clock after restart",
        )

        rejected = subprocess.run(
            [str(appctl), "install", str(package_b), "--key",
             str(root / "keys/edgec-eapp.pub"), "--sock", str(root / "appctl.sock")],
            capture_output=True,
            text=True,
            timeout=10,
        )
        if rejected.returncode == 0:
            raise Failure("install accepted a package from an unexpected signer")

        appctl_json(appctl, str(root / "appctl.sock"), "install", str(package),
                    "--key", str(root / "keys/edgec-eapp.pub"))
        def running():
            app = installed()
            if app and app["id"] == APP_ID and app["state"] == 2 and app["restart_count"] == 0:
                return app
            return None

        app = wait_for(running, 10, "installed app running")
        if app["id"] != APP_ID:
            raise Failure(f"unexpected install state: {app}")
        if not (root / "apps" / APP_ID / "app.wasm").exists():
            raise Failure("installed wasm file missing")

        # The install persisted the manifest schema; the operator can set a
        # declared key, and readonly, unknown, or out-of-range keys are rejected.
        appctl_json(appctl, str(root / "appctl.sock"), "settings", "set", APP_ID,
                    "threshold", "250")
        for key, value in (("ro", "\"locked\""), ("unknown", "1"), ("level", "11")):
            rejected_set = subprocess.run(
                [str(appctl), "settings", "set", APP_ID, key, value,
                 "--sock", str(root / "appctl.sock")],
                capture_output=True,
                text=True,
                timeout=10,
            )
            if rejected_set.returncode == 0:
                raise Failure(f"settings set accepted {key}={value}")
        import sqlite3

        con = sqlite3.connect(str(root / "iems.db"), timeout=5)
        try:
            trust = con.execute(
                "SELECT trust_level, verified FROM publisher_trust WHERE publisher_id=?",
                (APP_ID,),
            ).fetchone()
        finally:
            con.close()
        if trust != (2, 1):
            raise Failure(f"publisher trust not recorded: {trust}")
        child = wait_for(lambda: app_host_children(proc.pid), 10, "app-host child")
        uid = app_host_uid(child[0])
        if uid < 20000 or uid > 29999:
            raise Failure(f"app-host runs as uid {uid}, expected the sandbox range")
        if app_host_status(child[0], "NoNewPrivs:") != "1":
            raise Failure("app-host did not get no_new_privs")
        if int(app_host_status(child[0], "CapEff:"), 16) != 0:
            raise Failure("app-host kept capabilities")

        # Crash-consistency: the product dies after the package swap and before
        # the registry commit. A restart must keep the old version, then a
        # normal upgrade must succeed.
        stop_iems(proc)
        proc = start_iems({"EDGEC_TEST_CRASH_AFTER_UPGRADE_SWAP": "1"})
        wait_for(lambda: (root / "appctl.sock").exists(), 10, "appctl socket")
        wait_for(lambda: appctl_json(appctl, str(root / "appctl.sock"), "status"), 10, "status")
        wait_for(
            lambda: appctl_json(appctl, str(root / "appctl.sock"), "time")["state"] == "trusted",
            10,
            "trusted clock before the upgrade",
        )
        try:
            subprocess.run(
                [str(appctl), "upgrade", APP_ID, str(package_v2),
                 "--sock", str(root / "appctl.sock")],
                capture_output=True,
                text=True,
                timeout=10,
            )
        except subprocess.SubprocessError:
            pass
        wait_for(lambda: proc.poll() is not None, 10, "crash after upgrade swap")
        stop_iems(proc)
        proc = start_iems()
        wait_for(lambda: (root / "appctl.sock").exists(), 10, "appctl socket")
        wait_for(lambda: appctl_json(appctl, str(root / "appctl.sock"), "status"), 10, "status")
        app = wait_for(lambda: installed(), 10, "registry after upgrade crash")
        if app["version"] != "1.0.0":
            raise Failure(f"upgrade crash committed version {app['version']}")
        appctl_json(appctl, str(root / "appctl.sock"), "upgrade", APP_ID, str(package_v2))
        wait_for(
            lambda: installed()["version"] == "1.1.0",
            10,
            "upgrade after crash recovery",
        )
        child = wait_for(
            lambda: app_host_children(proc.pid) if installed()["state"] == 2 else None,
            15,
            "app after upgrade",
        )

        for attempt in range(1, RESTART_CAP + 2):
            # Refresh the child PID: the upgrade and reconcile paths can replace it
            # between the capture above and the kill, and a stale PID would leave the
            # current app running with restart_count 0.
            child = wait_for(
                lambda: app_host_children(proc.pid) if installed()["state"] == 2 else None,
                5,
                f"app before restart {attempt}",
            )
            old_pid = child[0]
            os.kill(old_pid, signal.SIGKILL)
            if attempt <= RESTART_CAP:
                def restarted():
                    app = installed()
                    kids = app_host_children(proc.pid)
                    if kids and kids[0] != old_pid and app["state"] == 2 and app[
                            "restart_count"] >= attempt:
                        return kids
                    return None
                child = wait_for(restarted, 20, f"restart {attempt}")
            else:
                def isolated():
                    app = installed()
                    # ADR-0024: crash window over cap -> QUARANTINED (5), not FAULTED (4)
                    return app["state"] == 5 and app["restart_count"] >= attempt and not app_host_children(
                        proc.pid)
                wait_for(isolated, 20, "isolation after the fault cap")

        appctl_json(appctl, str(root / "appctl.sock"), "start", APP_ID)
        child = wait_for(
            lambda: app_host_children(proc.pid) if installed()["state"] == 2 else None,
            15,
            "manual start",
        )
        # ADR-0024 manual start from QUARANTINED is the operator reset:
        # it clears the crash window and restart_count.
        if installed()["restart_count"] != 0:
            raise Failure(f"manual start did not reset quarantined streak: {installed()}")

        snapshot = appctl_json(appctl, str(root / "appctl.sock"), "snapshot")
        if snapshot.get("status") != "ok" or not Path(snapshot["path"]).exists():
            raise Failure(f"snapshot failed: {snapshot}")
        generation = int(snapshot["generation"])
        if generation <= 0:
            raise Failure(f"snapshot generation did not advance: {generation}")

        last_child = child[0]
        stop_iems(proc)
        wait_for(lambda: not Path(f"/proc/{last_child}").exists(), 5,
                 "app-host exit with the product process")
        proc = start_iems()
        wait_for(lambda: (root / "appctl.sock").exists(), 10, "appctl socket after restart")
        app = wait_for(lambda: installed(), 10, "registry after restart")
        if app["id"] != APP_ID or app["state"] != 2 or app["restart_count"] != 0:
            raise Failure(f"registry did not survive the restart: {app}")
        wait_for(lambda: app_host_children(proc.pid), 15, "boot reactivation")

        # Desired-state reconcile: a registry edit that no command path writes
        # must converge within one period.
        set_registry(root / "iems.db", "UPDATE app_registry SET desired_state=0 WHERE id=?", (APP_ID,))
        wait_for(lambda: not app_host_children(proc.pid) and installed()["state"] == 3, 10,
                 "reconcile stopped the app")
        set_registry(root / "iems.db",
                     "UPDATE app_registry SET desired_state=1, state=2 WHERE id=?", (APP_ID,))
        wait_for(lambda: app_host_children(proc.pid) and installed()["state"] == 2, 10,
                 "reconcile restarted the app")

        print(
            "ok: install, {} restarts, isolation, manual start, snapshot gen {}, boot reactivation, reconcile".format(
                RESTART_CAP, generation
            )
        )
        return 0
    except Failure as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        try:
            if proc is not None:
                print(f"children: {app_host_children(proc.pid)}", file=sys.stderr)
            if (root / "appctl.sock").exists():
                printed = subprocess.run(
                    [str(appctl), "list", "--sock", str(root / "appctl.sock")],
                    capture_output=True,
                    text=True,
                    timeout=5,
                )
                print(f"state: {printed.stdout.strip()} {printed.stderr.strip()}", file=sys.stderr)
        except (OSError, subprocess.SubprocessError) as diag:
            print(f"diag failed: {diag}", file=sys.stderr)
        for label, path in (("iems.log", log_path), ("launcher.log", root / "launcher.log")):
            try:
                tail = path.read_text().splitlines()[-40:]
            except OSError:
                continue
            if tail:
                print(f"--- {label} (tail) ---", file=sys.stderr)
                print("\n".join(tail), file=sys.stderr)
        return 1
    finally:
        if proc is not None:
            stop_iems(proc)
        if LAUNCHER_PID:
            try:
                os.kill(LAUNCHER_PID, signal.SIGTERM)
            except ProcessLookupError:
                pass
        if bus is not None:
            bus.close()
        log.close()
        for pattern in (f"{shm_name}*", f"edgeos_shadow_{shm_name}*"):
            for path in Path("/dev/shm").glob(pattern):
                try:
                    path.unlink()
                except OSError:
                    pass
        if not args.keep:
            shutil.rmtree(root, ignore_errors=True)
        else:
            print(f"kept {root}")


def set_registry(db_path, sql, args):
    import sqlite3

    con = sqlite3.connect(str(db_path), timeout=5)
    try:
        con.execute("PRAGMA busy_timeout=3000")
        con.execute(sql, args)
        con.commit()
    finally:
        con.close()


def free_port():
    sock = socket.socket()
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
    sock.close()
    return port


if __name__ == "__main__":
    sys.exit(main())
