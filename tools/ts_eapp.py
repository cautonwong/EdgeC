#!/usr/bin/env python3
"""One-command TypeScript script-profile `.eapp` workflow.

From zero to a signed business package plus a local QuickJS simulation:

    python3 tools/ts_eapp.py all my-app --out ~/my-app
    python3 tools/ts_eapp.py build ~/my-app
    python3 tools/ts_eapp.py sim ~/my-app

Subcommands
-----------
* ``init <name> --out DIR [--force]``: scaffold ``main.ts``, ``manifest.json``,
  ``sim.json``, ``.gitignore`` and ``README.md``.
* ``build <appdir>``: strip ``main.ts`` to ``dist/main.js``, fill
  ``entry_sha256`` into ``dist/manifest.json``, generate a local signing key if
  missing (never overwriting an existing key), sign with ``edgeos-pack build``
  and self-check with ``edgeos-pack verify``.
* ``sim <appdir>``: verify the signed package FIRST (a tampered package exits
  non-zero before any script runs), extract manifest and payload from the
  signed envelope, re-check ``entry_sha256``, derive grants/limits the same way
  the launcher does, compile the cached local QuickJS sim host and run it
  against fake point values from ``sim.json``.
* ``all <name> --out DIR``: init (reusing an existing scaffold without
  overwriting edits) -> build -> sim.

Python standard library only, matching ``tools/ts_eapp_strip.py``.  The signing
seed is only passed to ``edgeos-pack`` by path; this tool never opens, reads or
prints the seed contents.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import ts_eapp_strip  # noqa: E402

NAME_RE = re.compile(r"^[a-z][a-z0-9-]{0,62}$")
VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")
PLACEHOLDER_HASH = "0" * 64
EAPP_MAGIC = b"EDGEAPP1\n"
EAPP_KEY_ID_LEN = 32
EAPP_SIGNATURE_LEN = 64
EAPP_MAX_MANIFEST = 64 * 1024
EAPP_MAX_PAYLOAD = 16 * 1024 * 1024
DEFAULT_PACK_IMPL = "cmake -S . -B build-ts-eapp -DCMAKE_BUILD_TYPE=Release " \
                    "-DENABLE_WEB_BUILD=OFF && cmake --build build-ts-eapp " \
                    "--target edgeos-pack"


class ToolError(Exception):
    """A named failure reported to the user with a non-zero exit."""


def repo_root() -> str:
    """Repository root: two levels above tools/ts_eapp.py."""
    return os.path.dirname(HERE)


def short_hash(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()[:12]


def validate_name(name: str) -> str:
    if not NAME_RE.match(name):
        raise ToolError(
            f"invalid app name {name!r}: must start with a lowercase letter "
            "and contain only [a-z0-9-] (max 63 chars)")
    return name


# ---------------------------------------------------------------------------
# Scaffold
# ---------------------------------------------------------------------------

def main_ts_template(name: str) -> str:
    return f"""// {name}: EdgeC TypeScript script-profile app scaffold.
//
// Workflow:
//   python3 tools/ts_eapp.py build <this-dir>   # strip + sign + verify
//   python3 tools/ts_eapp.py sim <this-dir>     # run the signed payload locally
//
// Edit the business logic in run() below.  The device never receives this .ts
// file: ts_eapp.py strips type syntax with tools/ts_eapp_strip.py and signs
// the single-file JavaScript product into dist/<id>-<version>.eapp.
//
// TypeScript subset accepted by the stripper: interface, type aliases, type
// annotations, `as` assertions, generic parameters, and readonly/public/
// private/protected class modifiers.  enum, namespace, decorators and bare
// import/export are rejected (see sdk/README.md).  Keep this app in one file
// with no imports or exports.
//
// The host exposes exactly five functions on the global edgeos object:
//   edgeos.point_resolve(name) -> {{handle, access}}
//   edgeos.point_read(handle) -> {{value, quality, source_ts}}
//   edgeos.point_publish(handle, value, quality?, source_ts?)
//   edgeos.log(level, message)
//   edgeos.health_report(status, error_count, detail?)

interface PointSample {{
  readonly value: number;
  readonly quality: string;
  readonly source_ts: number;
}}

interface ResolvedPoint {{
  readonly handle: number;
  readonly access: string;
}}

interface MovingAverage {{
  push(sample: number): number;
  size(): number;
}}

type WindowValues = number[];

class SlidingWindowAverage {{
  private readonly capacity: number;
  private readonly window: WindowValues = [];

  constructor(capacity: number) {{
    this.capacity = capacity;
  }}

  public push(sample: number): number {{
    if (this.window.length >= this.capacity) {{
      this.window.shift();
    }}
    this.window.push(sample);
    let sum: number = 0.0;
    for (const value of this.window) {{
      sum += value;
    }}
    return sum / this.window.length;
  }}

  public size(): number {{
    return this.window.length;
  }}
}}

function clamp<T extends number>(value: T, low: number, high: number): number {{
  if (value < low) return low;
  if (value > high) return high;
  return value as number;
}}

// Keep these constants in sync with manifest.json capabilities:
//   READ_POINT    must be listed in capabilities.tags.read
//   PUBLISH_POINT must be listed in capabilities.points.publish
const APP_NAME: string = "{name}";
const READ_POINT: string = "U_A";
const PUBLISH_POINT: string = "app." + APP_NAME + ".value";
const WINDOW_SIZE: number = 4;
const CLAMP_LOW: number = 0.0;
const CLAMP_HIGH: number = 300.0;

function run(): void {{
  const readPoint: ResolvedPoint = edgeos.point_resolve(READ_POINT) as ResolvedPoint;
  if (readPoint.access !== "read") {{
    throw new Error(READ_POINT + " is not readable");
  }}
  const readHandle: number = readPoint.handle!;

  const publishPoint: ResolvedPoint =
    edgeos.point_resolve(PUBLISH_POINT) as ResolvedPoint;
  if (publishPoint.access !== "publish") {{
    throw new Error(PUBLISH_POINT + " is not publishable");
  }}
  const publishHandle: number = publishPoint.handle!;

  // Change the business logic here: four-sample sliding average of U_A,
  // clamped to [CLAMP_LOW, CLAMP_HIGH], published, logged and reported healthy.
  const average: SlidingWindowAverage = new SlidingWindowAverage(WINDOW_SIZE);
  let smoothed: number = 0.0;
  for (let i: number = 0; i < WINDOW_SIZE; i++) {{
    const sample: PointSample = edgeos.point_read(readHandle) as PointSample;
    smoothed = average.push(sample.value as number);
  }}
  const bounded: number = clamp<number>(smoothed, CLAMP_LOW, CLAMP_HIGH);
  edgeos.point_publish(publishHandle, bounded, "good", 0);
  edgeos.log(
    "info",
    APP_NAME + " published " + bounded.toFixed(1) + " from " +
      average.size() + " samples",
  );
  edgeos.health_report("online", 0, null);
}}

run();
"""


def manifest_template(name: str) -> str:
    manifest = {
        "abi": 2,
        "capabilities": {
            "log": True,
            "points": {
                "publish": [f"app.{name}.value"],
                "reason": "publishes the clamped sliding-window voltage average",
            },
            "tags": {
                "read": ["U_A"],
                "reason": "reads phase-A voltage samples for the moving average",
                "write": [],
            },
        },
        "entry": "main.js",
        "entry_sha256": PLACEHOLDER_HASH,
        "execution_profile": "script",
        "id": name,
        "language": "ts",
        "limits": {
            "callsPerSec": 100,
            "cpuMsPerSec": 500,
            "heapKb": 256,
            "pidsMax": 16,
            "publishPerSec": 10,
            "storage_kb": 64,
        },
        "version": "1.0.0",
    }
    return json.dumps(manifest, indent=1, sort_keys=True) + "\n"


def sim_json_template() -> str:
    payload = {
        "_comment": "Point reads consume values in order; after the last value "
                    "the last value repeats.",
        "points": {"U_A": [220.0, 221.0, 220.5, 222.5]},
    }
    return json.dumps(payload, indent=2) + "\n"


def readme_template(name: str) -> str:
    return f"""# {name}

这是一个由 `tools/ts_eapp.py init` 生成的 TypeScript script-profile `.eapp`
脚手架。脚本以单文件 TypeScript 编写，打包时由 strip 工具去掉类型语法后签名为
`.eapp`。

## 三条命令（在仓库根目录执行）

```sh
# 一条命令：init -> strip/build -> keygen -> sign -> verify -> local-sim
python3 tools/ts_eapp.py all {name} --out <目录>

# 改完 main.ts 后单独构建（strip、填 entry_sha256、签名、verify）
python3 tools/ts_eapp.py build <目录>

# 本地仿真运行签名包内的 payload（先验签，再跑）
python3 tools/ts_eapp.py sim <目录>
```

## 修改业务流程

- `main.ts`：业务逻辑都在这里。调用 `edgeos` 五个全局函数，保持单文件、无
  `import`/`export`；只使用 strip 支持的 TypeScript 子集（见 `sdk/README.md`
  的 TypeScript 一节）。改读点或 publish 点时同步修改常量。
- `manifest.json`：声明 `capabilities.tags.read`（读哪些点）、
  `capabilities.points.publish`（只能发布 `app.<name>.*`）、`capabilities.log`，
  每项都要写 `reason`；`limits` 里 `heapKb` 会被 clamp 到 256..16384 KiB，
  `cpuMsPerSec` 缺省 100 并 clamp 到 10..5000 ms。`entry_sha256` 是全零占位，
  `build` 会把算好的哈希写进 `dist/manifest.json`，不改这里的源文件。
- `sim.json`：本地仿真的假点位值。每个点位按列表顺序返回值，读完序列后重复
  最后一个值；`sim` 只读取本文件给 `point_read` 喂数据，不访问真实设备。
- 迭代流程：改 `main.ts`（或 `manifest.json` / `sim.json`）→
  `python3 tools/ts_eapp.py build <目录>` → `python3 tools/ts_eapp.py sim <目录>`。

## 私钥警告

- `keys/edgec-eapp.seed` 是签名私钥（由 `edgeos-pack keygen` 本地生成，权限
  0600）。**绝不入库、不外发、不贴聊天记录**；`.gitignore` 已忽略 `keys/`。
- `keys/edgec-eapp.pub` 是公钥，需要通过部署流程 provision 到设备的信任环后，
  设备上的 `edgeos-launcher` 才能验签并接受这个包。
- 密钥丢失或更换后，必须重新把新的公钥 provision 到设备信任环，否则设备会因
  `unknown_key`/`bad_signature` 拒绝旧公钥签出的包。已有密钥时 `build` 绝不
  覆盖。
- `sim` 是本地仿真：使用真实 QuickJS host + 假点位值，**不是真机**。真机尚未
  验证；one-shot、heap clamp、launcher 沙箱/降权等产品路径行为不在 sim 内。
"""


def gitignore_template() -> str:
    return (
        "# Local signing keys: the seed is the signing private key, never commit it.\n"
        "keys/\n"
        "# Build outputs (stripped JS, filled manifest, signed .eapp, cached sim host).\n"
        "dist/\n"
    )


SCAFFOLD_FILES = ("main.ts", "manifest.json", "sim.json", ".gitignore", "README.md")


def scaffold_contents(name: str) -> dict[str, str]:
    return {
        "main.ts": main_ts_template(name),
        "manifest.json": manifest_template(name),
        "sim.json": sim_json_template(),
        ".gitignore": gitignore_template(),
        "README.md": readme_template(name),
    }


def _write_text(path: str, text: str) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="") as handle:
        handle.write(text)


def is_scaffold_dir(out_dir: str) -> bool:
    return all(os.path.isfile(os.path.join(out_dir, name))
               for name in ("main.ts", "manifest.json", "sim.json"))


def write_scaffold(name: str, out_dir: str, force: bool, label: str) -> None:
    if os.path.exists(out_dir) and not os.path.isdir(out_dir):
        raise ToolError(f"{out_dir} exists and is not a directory")
    if os.path.isdir(out_dir) and os.listdir(out_dir) and not force:
        raise ToolError(
            f"{out_dir} already exists and is not empty; refusing to overwrite "
            "(use --force to write the scaffold files anyway)")
    for filename, text in scaffold_contents(name).items():
        _write_text(os.path.join(out_dir, filename), text)
    print(f"[{label}] scaffold -> {out_dir} "
          f"({', '.join(SCAFFOLD_FILES)})")


def cmd_init(name: str, out_dir: str, force: bool) -> int:
    validate_name(name)
    out_dir = os.path.abspath(os.path.expanduser(out_dir))
    write_scaffold(name, out_dir, force, "init")
    return 0


# ---------------------------------------------------------------------------
# edgeos-pack discovery
# ---------------------------------------------------------------------------

def _auto_build_pack(root: str) -> str:
    build_dir = os.path.join(root, "build-ts-eapp")
    manual = f"cd {root} && {DEFAULT_PACK_IMPL}"
    print(f"[pack] edgeos-pack not found; configuring and building it in "
          f"{build_dir} (this takes ~20s)", file=sys.stderr)
    cmake = shutil.which("cmake")
    if not cmake:
        raise ToolError(
            "cmake not found, cannot auto-build edgeos-pack; install cmake or "
            f"build manually:\n  {manual}")
    steps = [
        [cmake, "-S", root, "-B", build_dir,
         "-DCMAKE_BUILD_TYPE=Release", "-DENABLE_WEB_BUILD=OFF"],
        [cmake, "--build", build_dir, "--target", "edgeos-pack"],
    ]
    for cmd in steps:
        print(f"[pack] $ {' '.join(cmd)}", file=sys.stderr)
        proc = subprocess.run(cmd, cwd=root, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True)
        if proc.stdout:
            sys.stderr.write(proc.stdout)
            sys.stderr.flush()
        if proc.returncode != 0:
            raise ToolError(
                f"edgeos-pack auto-build failed (rc={proc.returncode}); build "
                f"manually:\n  {manual}")
    path = os.path.join(build_dir, "tools", "edgeos-pack", "edgeos-pack")
    if not (os.path.isfile(path) and os.access(path, os.X_OK)):
        raise ToolError(
            f"edgeos-pack auto-build finished but {path} is missing; build "
            f"manually:\n  {manual}")
    print(f"[pack] built {path}", file=sys.stderr)
    return path


def resolve_pack_bin(explicit: str | None, auto_build: bool) -> str:
    root = repo_root()
    if explicit:
        path = os.path.abspath(os.path.expanduser(explicit))
        if not (os.path.isfile(path) and os.access(path, os.X_OK)):
            raise ToolError(f"--pack-bin is not an executable file: {explicit}")
        return path
    env_path = os.environ.get("EDGEC_PACK_BIN")
    if env_path:
        path = os.path.abspath(os.path.expanduser(env_path))
        if not (os.path.isfile(path) and os.access(path, os.X_OK)):
            raise ToolError(
                f"EDGEC_PACK_BIN is not an executable file: {env_path}")
        return path
    candidates = []
    for entry in os.listdir(root) if os.path.isdir(root) else []:
        if not entry.startswith("build"):
            continue
        path = os.path.join(root, entry, "tools", "edgeos-pack", "edgeos-pack")
        if os.path.isfile(path) and os.access(path, os.X_OK):
            candidates.append(path)
    if candidates:
        candidates.sort(key=lambda p: os.path.getmtime(p), reverse=True)
        return candidates[0]
    which = shutil.which("edgeos-pack")
    if which:
        return which
    if auto_build:
        return _auto_build_pack(root)
    raise ToolError(
        "edgeos-pack not found (searched --pack-bin, EDGEC_PACK_BIN, "
        f"{root}/build*/tools/edgeos-pack/edgeos-pack and PATH); "
        f"--no-auto-build is set, build it manually:\n  {DEFAULT_PACK_IMPL}")


def run_pack(pack: str, args: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run([pack, *args], capture_output=True, text=True)


def _pack_diag(proc: subprocess.CompletedProcess) -> str:
    text = (proc.stdout + proc.stderr).strip()
    return text if text else f"rc={proc.returncode}"


# ---------------------------------------------------------------------------
# build
# ---------------------------------------------------------------------------

def _load_json(path: str, what: str) -> dict:
    try:
        with open(path, "r", encoding="utf-8") as handle:
            data = json.load(handle)
    except OSError as exc:
        raise ToolError(f"cannot read {what} {path}: {exc}") from exc
    except json.JSONDecodeError as exc:
        raise ToolError(f"{what} {path} is not valid JSON: {exc}") from exc
    if not isinstance(data, dict):
        raise ToolError(f"{what} {path} must be a JSON object")
    return data


def _app_identity(appdir: str) -> tuple[dict, str, str]:
    manifest_path = os.path.join(appdir, "manifest.json")
    manifest = _load_json(manifest_path, "manifest")
    app_id = manifest.get("id")
    version = manifest.get("version")
    if not isinstance(app_id, str) or not NAME_RE.match(app_id):
        raise ToolError(f"manifest id {app_id!r} must match [a-z][a-z0-9-]{{0,62}}")
    if not isinstance(version, str) or not VERSION_RE.match(version):
        raise ToolError(f"manifest version {version!r} must be x.y.z")
    return manifest, app_id, version


def validate_entry(manifest: dict) -> str:
    """Validate that ``entry`` is a plain ``.js`` basename inside ``dist/``."""
    entry = manifest.get("entry")
    if (not isinstance(entry, str) or not entry or "\x00" in entry
            or "/" in entry or "\\" in entry
            or os.path.basename(entry) != entry
            or entry in (".", "..") or not entry.endswith(".js")
            or not entry[:-3]):
        raise ToolError(
            f"manifest entry must be a plain .js basename, got {entry!r}")
    return entry


def validate_execution_profile(manifest: dict) -> None:
    """Only the ``script`` execution profile is supported by this workflow."""
    profile = manifest.get("execution_profile")
    if profile != "script":
        raise ToolError(
            f"manifest execution_profile must be 'script', got {profile!r}")


def _path_within(root: str, candidate: str) -> bool:
    try:
        return os.path.commonpath([root, candidate]) == root
    except ValueError:
        return False


def package_path(appdir: str, manifest: dict, app_id: str, version: str) -> str:
    validate_entry(manifest)
    return os.path.join(appdir, "dist", f"{app_id}-{version}.eapp")


def cmd_build(appdir: str, pack_bin: str | None, no_auto_build: bool) -> dict:
    appdir = os.path.abspath(os.path.expanduser(appdir))
    if not os.path.isdir(appdir):
        raise ToolError(f"app directory does not exist: {appdir}")
    manifest, app_id, version = _app_identity(appdir)
    entry = validate_entry(manifest)
    validate_execution_profile(manifest)
    source_name = entry[:-3] + ".ts"
    source_path = os.path.join(appdir, source_name)
    appdir_real = os.path.realpath(appdir)
    if not _path_within(appdir_real, os.path.realpath(source_path)):
        raise ToolError(
            f"TypeScript source {source_name} resolves outside app directory: "
            f"{os.path.realpath(source_path)}")
    if not os.path.isfile(source_path):
        raise ToolError(f"TypeScript source missing: {source_path}")
    dist_dir = os.path.join(appdir, "dist")
    js_path = os.path.join(dist_dir, entry)
    dist_real = os.path.realpath(dist_dir)
    if not _path_within(appdir_real, dist_real):
        raise ToolError(
            f"dist directory {dist_dir} resolves outside app directory: "
            f"{dist_real}")
    if not _path_within(dist_real, os.path.realpath(js_path)):
        raise ToolError(
            f"compiled output {entry} resolves outside dist directory: "
            f"{os.path.realpath(js_path)}")

    with open(source_path, "r", encoding="utf-8") as handle:
        ts_source = handle.read()
    try:
        js_source = ts_eapp_strip.strip_types(ts_source, source_name)
    except ts_eapp_strip.StripError as exc:
        raise ToolError(
            f"{source_path}:{exc.line}: error: {exc.message}") from exc
    os.makedirs(dist_dir, exist_ok=True)
    with open(js_path, "w", encoding="utf-8", newline="") as handle:
        handle.write(js_source)
    js_bytes = js_source.encode("utf-8")
    digest = hashlib.sha256(js_bytes).hexdigest()
    print(f"[build] strip {source_name} -> dist/{entry} "
          f"({len(js_bytes)} bytes, sha256 {digest[:12]})")

    filled = dict(manifest)
    filled["entry_sha256"] = digest
    filled_manifest = os.path.join(dist_dir, "manifest.json")
    _write_text(filled_manifest, json.dumps(filled, indent=1, sort_keys=True) + "\n")
    print(f"[build] manifest -> dist/manifest.json (entry_sha256 {digest[:12]}...)")

    pack = resolve_pack_bin(pack_bin, auto_build=not no_auto_build)

    keys_dir = os.path.join(appdir, "keys")
    seed_path = os.path.join(keys_dir, "edgec-eapp.seed")
    pub_path = os.path.join(keys_dir, "edgec-eapp.pub")
    seed_exists = os.path.exists(seed_path)
    pub_exists = os.path.exists(pub_path)
    if seed_exists and pub_exists:
        print("[build] keys present, reusing keys/edgec-eapp.seed (not read)")
    elif seed_exists or pub_exists:
        raise ToolError(
            f"keys directory {keys_dir} is incomplete "
            f"(seed={'yes' if seed_exists else 'no'}, "
            f"pub={'yes' if pub_exists else 'no'}); refusing to overwrite, "
            "move the directory aside to regenerate the key pair")
    else:
        proc = run_pack(pack, ["keygen", "--out-dir", keys_dir])
        if proc.returncode != 0:
            raise ToolError(f"edgeos-pack keygen failed: {_pack_diag(proc)}")
        if not (os.path.isfile(seed_path) and os.path.isfile(pub_path)):
            raise ToolError(
                f"edgeos-pack keygen did not create {seed_path} and {pub_path}")
        print("[build] keygen -> keys/edgec-eapp.seed (0600), keys/edgec-eapp.pub")

    out_pkg = package_path(appdir, manifest, app_id, version)
    proc = run_pack(pack, [
        "build", "--manifest", filled_manifest, "--payload", js_path,
        "--seed", seed_path, "--out", out_pkg,
    ])
    if proc.returncode != 0:
        raise ToolError(f"edgeos-pack build failed: {_pack_diag(proc)}")
    with open(out_pkg, "rb") as handle:
        pkg_bytes = handle.read()
    print(f"[build] sign -> dist/{os.path.basename(out_pkg)} "
          f"({len(pkg_bytes)} bytes, sha256 {short_hash(pkg_bytes)})")

    proc = run_pack(pack, ["verify", "--package", out_pkg, "--pubkey", pub_path])
    if proc.returncode != 0:
        raise ToolError(f"self-check verify failed: {_pack_diag(proc)}")
    verify_line = proc.stdout.strip().splitlines()
    print(f"[build] verify ok: {verify_line[-1] if verify_line else 'ok'}")
    return {
        "appdir": appdir,
        "package": out_pkg,
        "pubkey": pub_path,
        "manifest": manifest,
        "app_id": app_id,
        "version": version,
    }


# ---------------------------------------------------------------------------
# sim
# ---------------------------------------------------------------------------

def parse_envelope(data: bytes) -> tuple[bytes, bytes]:
    """Parse the .eapp envelope with strict bounds; reject trailing data."""
    pos = 0

    def need(size: int, what: str) -> bytes:
        nonlocal pos
        if size < 0 or pos + size > len(data):
            raise ToolError(
                f"package truncated while reading {what} at offset {pos} "
                f"(need {size}, have {len(data) - pos})")
        chunk = data[pos:pos + size]
        pos += size
        return chunk

    if len(data) < len(EAPP_MAGIC):
        raise ToolError("package truncated while reading magic")
    if need(len(EAPP_MAGIC), "magic") != EAPP_MAGIC:
        raise ToolError("package bad magic (expected EDGEAPP1\\n)")
    need(EAPP_KEY_ID_LEN, "key_id")
    manifest_len = struct.unpack("<I", need(4, "manifest_len"))[0]
    if manifest_len > EAPP_MAX_MANIFEST:
        raise ToolError(f"manifest too large: {manifest_len} bytes")
    manifest_bytes = need(manifest_len, "manifest")
    payload_len = struct.unpack("<I", need(4, "payload_len"))[0]
    if payload_len == 0:
        raise ToolError("package payload is empty")
    if payload_len > EAPP_MAX_PAYLOAD:
        raise ToolError(f"payload too large: {payload_len} bytes")
    payload = need(payload_len, "payload")
    sig_len = struct.unpack("<I", need(4, "signature_len"))[0]
    if sig_len != EAPP_SIGNATURE_LEN:
        raise ToolError(f"bad signature_len {sig_len} (expected 64)")
    need(sig_len, "signature")
    if pos != len(data):
        raise ToolError(
            f"trailing data: {len(data) - pos} bytes after signature")
    return manifest_bytes, payload


def _clamp(value: int, low: int, high: int) -> int:
    return max(low, min(high, value))


def derive_sim_config(appdir: str, manifest: dict) -> tuple[str, int]:
    """Build the sim host line-format config from signed manifest + sim.json."""
    validate_execution_profile(manifest)
    caps = manifest.get("capabilities")
    if caps is None:
        caps = {}
    if not isinstance(caps, dict):
        raise ToolError("manifest capabilities must be an object")
    tags = caps.get("tags") or {}
    points_cap = caps.get("points") or {}
    if not isinstance(tags, dict) or not isinstance(points_cap, dict):
        raise ToolError("manifest capabilities.tags/points must be objects")
    read_list = tags.get("read") or []
    publish_list = points_cap.get("publish") or []
    if not isinstance(read_list, list) or not isinstance(publish_list, list):
        raise ToolError("manifest capability scopes must be arrays")
    for name in read_list + publish_list:
        if not isinstance(name, str) or not name or any(c.isspace() for c in name):
            raise ToolError(f"invalid capability scope name: {name!r}")
    log_allowed = caps.get("log", False)
    if not isinstance(log_allowed, bool):
        raise ToolError("manifest capabilities.log must be boolean")

    limits = manifest.get("limits") or {}
    if not isinstance(limits, dict):
        raise ToolError("manifest limits must be an object")
    heap_kb = limits.get("heapKb", 1024)
    cpu_ms = limits.get("cpuMsPerSec", 100)
    if not isinstance(heap_kb, int) or isinstance(heap_kb, bool) or heap_kb <= 0:
        raise ToolError(f"manifest limits.heapKb must be a positive integer, got {heap_kb!r}")
    if not isinstance(cpu_ms, int) or isinstance(cpu_ms, bool) or cpu_ms <= 0:
        raise ToolError(
            f"manifest limits.cpuMsPerSec must be a positive integer, got {cpu_ms!r}")
    heap_kb = _clamp(heap_kb, 256, 16384)
    timeout_ms = _clamp(cpu_ms, 10, 5000)

    sim_path = os.path.join(appdir, "sim.json")
    sim_data = _load_json(sim_path, "sim config")
    points = sim_data.get("points")
    if points is None:
        points = {}
    if not isinstance(points, dict):
        raise ToolError(f"{sim_path}: points must be an object")

    lines = [
        f"heap_kb {heap_kb}",
        f"timeout_ms {timeout_ms}",
        f"log {1 if log_allowed else 0}",
    ]
    handle = 1
    for name in read_list:
        lines.append(f"read {name} {handle}")
        handle += 1
    for name in publish_list:
        lines.append(f"publish {name} {handle}")
        handle += 1
    for name, values in points.items():
        if not isinstance(name, str) or not name or any(c.isspace() for c in name):
            raise ToolError(f"{sim_path}: invalid point name {name!r}")
        if not isinstance(values, list) or not values:
            raise ToolError(
                f"{sim_path}: point {name!r} must list at least one number")
        tokens = []
        for value in values:
            if isinstance(value, bool) or not isinstance(value, (int, float)):
                raise ToolError(
                    f"{sim_path}: point {name!r} has non-numeric value {value!r}")
            number = float(value)
            if not math.isfinite(number):
                raise ToolError(
                    f"{sim_path}: point {name!r} has non-finite value {value!r}")
            tokens.append(repr(number))
        lines.append(f"point {name} " + " ".join(tokens))
    return "\n".join(lines) + "\n", timeout_ms


def _sim_host_fingerprint(root: str, gcc: str) -> str:
    sim_src = os.path.join(root, "tools", "ts_eapp_sim_host.c")
    host_src = os.path.join(root, "components", "data_plane",
                            "script_eapp_host", "src", "script_eapp_host.c")
    host_hdr = os.path.join(root, "components", "data_plane",
                            "script_eapp_host", "include", "script_eapp_host.h")
    quickjs_lib = os.path.join(root, ".local", "linux-x86_64", "lib",
                               "libquickjs.a")
    for path in (sim_src, host_src, host_hdr):
        if not os.path.isfile(path):
            raise ToolError(f"sim host source missing: {path}")
    missing = []
    quickjs_hdr = os.path.join(root, ".local", "linux-x86_64", "include",
                               "quickjs", "quickjs.h")
    for path in (quickjs_hdr, quickjs_lib):
        if not os.path.isfile(path):
            missing.append(path)
    if missing:
        raise ToolError(
            "QuickJS prerequisite missing (vendored .local tree is incomplete): "
            + ", ".join(missing))
    digest = hashlib.sha256()
    digest.update(("flags=-std=c11 -Wall -Wextra -Werror -D_DEFAULT_SOURCE|"
                   f"gcc={gcc}|").encode("utf-8"))
    for path in (sim_src, host_src, host_hdr):
        digest.update(os.path.basename(path).encode("utf-8") + b"\0")
        with open(path, "rb") as handle:
            digest.update(hashlib.sha256(handle.read()).digest())
    return digest.hexdigest()


def build_sim_host(appdir: str) -> str:
    root = repo_root()
    gcc = shutil.which("gcc")
    if not gcc:
        raise ToolError("gcc not found: a C compiler is required to build the "
                        "local sim host")
    fingerprint = _sim_host_fingerprint(root, gcc)
    sim_dir = os.path.join(appdir, "dist", ".sim")
    exe = os.path.join(sim_dir, "ts_eapp_sim_host")
    stamp_path = os.path.join(sim_dir, "sources.sha256")
    if os.path.isfile(exe) and os.access(exe, os.X_OK) and \
            os.path.isfile(stamp_path):
        try:
            with open(stamp_path, "r", encoding="utf-8") as handle:
                cached = handle.read().strip()
        except OSError:
            cached = ""
        if cached == fingerprint:
            print(f"[sim] sim host cached: {exe}")
            return exe
    os.makedirs(sim_dir, exist_ok=True)
    sim_src = os.path.join(root, "tools", "ts_eapp_sim_host.c")
    host_src = os.path.join(root, "components", "data_plane",
                            "script_eapp_host", "src", "script_eapp_host.c")
    host_inc = os.path.join(root, "components", "data_plane",
                            "script_eapp_host", "include")
    quickjs_inc = os.path.join(root, ".local", "linux-x86_64", "include")
    quickjs_lib = os.path.join(root, ".local", "linux-x86_64", "lib",
                               "libquickjs.a")
    cmd = [
        gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-D_DEFAULT_SOURCE",
        f"-I{host_inc}", "-isystem", quickjs_inc,
        host_src, sim_src, quickjs_lib, "-lm", "-ldl", "-o", exe,
    ]
    print(f"[sim] compile sim host -> {exe}")
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise ToolError(
            f"sim host compile failed (rc={proc.returncode}):\n"
            f"{proc.stdout}{proc.stderr}")
    _write_text(stamp_path, fingerprint + "\n")
    return exe


def cmd_sim(appdir: str, pack_bin: str | None, no_auto_build: bool,
            package_opt: str | None, pubkey_opt: str | None) -> dict:
    appdir = os.path.abspath(os.path.expanduser(appdir))
    if not os.path.isdir(appdir):
        raise ToolError(f"app directory does not exist: {appdir}")
    manifest, app_id, version = _app_identity(appdir)
    if package_opt:
        package = os.path.abspath(os.path.expanduser(package_opt))
    else:
        package = package_path(appdir, manifest, app_id, version)
    if pubkey_opt:
        pubkey = os.path.abspath(os.path.expanduser(pubkey_opt))
    else:
        pubkey = os.path.join(appdir, "keys", "edgec-eapp.pub")
    if not os.path.isfile(package):
        raise ToolError(
            f"signed package not found: {package} (run build first or pass --package)")
    if not os.path.isfile(pubkey):
        raise ToolError(
            f"public key not found: {pubkey} (run build first or pass --pubkey)")

    pack = resolve_pack_bin(pack_bin, auto_build=not no_auto_build)
    # Security red line: verify the signed package BEFORE parsing or running
    # anything.  There is no --no-verify switch.
    proc = run_pack(pack, ["verify", "--package", package, "--pubkey", pubkey])
    if proc.returncode != 0:
        raise ToolError(
            f"package signature/integrity verification failed, refusing to run "
            f"the script: {_pack_diag(proc)}")
    verify_line = proc.stdout.strip().splitlines()
    print(f"[sim] verify ok: {verify_line[-1] if verify_line else 'ok'}")

    with open(package, "rb") as handle:
        data = handle.read()
    manifest_bytes, payload = parse_envelope(data)
    if b"\0" in manifest_bytes:
        raise ToolError("signed manifest contains NUL byte")
    try:
        signed_manifest = json.loads(manifest_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise ToolError(f"signed manifest is not valid JSON: {exc}") from exc
    if not isinstance(signed_manifest, dict):
        raise ToolError("signed manifest must be a JSON object")
    digest = hashlib.sha256(payload).hexdigest()
    expected = signed_manifest.get("entry_sha256")
    if not isinstance(expected, str) or expected != digest:
        raise ToolError(
            "entry_sha256 mismatch between signed manifest and payload "
            f"(manifest={expected!r}, payload={digest})")
    print(f"[sim] extracted payload from signed package "
          f"({len(payload)} bytes, sha256 {digest[:12]})")

    config_text, timeout_ms = derive_sim_config(appdir, signed_manifest)
    sim_host = build_sim_host(appdir)

    with tempfile.TemporaryDirectory(prefix="ts-eapp-sim-") as tmp:
        payload_path = os.path.join(tmp, "payload.js")
        config_path = os.path.join(tmp, "sim.cfg")
        with open(payload_path, "wb") as handle:
            handle.write(payload)
        _write_text(config_path, config_text)
        try:
            proc = subprocess.run(
                [sim_host, payload_path, config_path],
                capture_output=True, text=True,
                timeout=max(15, timeout_ms / 1000.0 + 15))
        except subprocess.TimeoutExpired as exc:
            raise ToolError(
                f"sim host did not exit within its timeout: {exc}") from exc
    if proc.stdout:
        sys.stdout.write(proc.stdout)
        sys.stdout.flush()
    if proc.stderr:
        sys.stderr.write(proc.stderr)
        sys.stderr.flush()
    if proc.returncode != 0:
        raise ToolError(
            f"sim host failed (rc={proc.returncode}); see the [sim] error line above")
    print("[sim] ok")
    return {"appdir": appdir, "package": package, "pubkey": pubkey}


# ---------------------------------------------------------------------------
# all
# ---------------------------------------------------------------------------

def cmd_all(name: str, out_dir: str, pack_bin: str | None,
            no_auto_build: bool) -> int:
    validate_name(name)
    out_dir = os.path.abspath(os.path.expanduser(out_dir))
    if is_scaffold_dir(out_dir):
        print(f"[init] reusing existing scaffold {out_dir} "
              "(user edits kept)")
    else:
        write_scaffold(name, out_dir, force=False, label="init")
    info = cmd_build(out_dir, pack_bin, no_auto_build)
    cmd_sim(out_dir, pack_bin, no_auto_build, None, None)
    print("[all] summary:")
    print(f"  package: {info['package']}")
    print(f"  pubkey:  {info['pubkey']}")
    print("  sim output is above this summary")
    print("  after editing main.ts, re-run:")
    print(f"    python3 tools/ts_eapp.py build {out_dir}")
    print(f"    python3 tools/ts_eapp.py sim {out_dir}")
    return 0


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _add_pack_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--pack-bin", default=None,
                        help="path to an edgeos-pack binary")
    parser.add_argument("--no-auto-build", action="store_true",
                        help="do not auto-build edgeos-pack when missing")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="ts_eapp.py",
        description="One-command TypeScript .eapp workflow: init, build, sim, all.")
    sub = parser.add_subparsers(dest="command", required=True)

    p_init = sub.add_parser("init", help="write a runnable app scaffold")
    p_init.add_argument("name")
    p_init.add_argument("--out", required=True)
    p_init.add_argument("--force", action="store_true",
                        help="overwrite scaffold files in a non-empty directory")

    p_build = sub.add_parser("build", help="strip, fill hash, keygen, sign, verify")
    p_build.add_argument("appdir")
    _add_pack_options(p_build)

    p_sim = sub.add_parser("sim", help="verify the signed package and run it locally")
    p_sim.add_argument("appdir")
    _add_pack_options(p_sim)
    p_sim.add_argument("--package", default=None,
                       help="signed .eapp to verify/run (default: dist/<id>-<version>.eapp)")
    p_sim.add_argument("--pubkey", default=None,
                       help="public key for verification (default: keys/edgec-eapp.pub)")

    p_all = sub.add_parser("all", help="init -> build -> sim")
    p_all.add_argument("name")
    p_all.add_argument("--out", required=True)
    _add_pack_options(p_all)
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    try:
        if args.command == "init":
            return cmd_init(args.name, args.out, args.force)
        if args.command == "build":
            cmd_build(args.appdir, args.pack_bin, args.no_auto_build)
            return 0
        if args.command == "sim":
            cmd_sim(args.appdir, args.pack_bin, args.no_auto_build,
                    args.package, args.pubkey)
            return 0
        if args.command == "all":
            return cmd_all(args.name, args.out, args.pack_bin, args.no_auto_build)
    except ToolError as exc:
        print(f"ts_eapp.py: error: {exc}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    sys.exit(main())
