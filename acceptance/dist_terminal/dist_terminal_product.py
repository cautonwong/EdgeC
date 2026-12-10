"""dist_terminal 产品壳:拉起真实 edge-ftu/edge-dtu 自检,再监听平台端口。

`--selftest` 在真实二进制的组合根里跑一遍 SOE 排序、SBO select/operate、
setting-group CRC 原子切换;退出码非 0 即产品不合格。自检通过后保持端口
监听,给平台一个稳定的进程生命周期。
"""
import argparse
import os
import socket
import subprocess
import sys
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("--port", type=int, required=True)
parser.add_argument("--product", choices=("ftu", "dtu"), required=True)
args = parser.parse_args()

repo_root = Path(__file__).resolve().parents[2]
explicit_build = os.environ.get("EDGEC_BUILD_DIR")
if explicit_build:
    build = explicit_build if os.path.isabs(explicit_build) else str(repo_root / explicit_build)
else:
    build = str(repo_root / "build")
binary = os.path.join(build, "products", args.product, "bin", f"edge-{args.product}")
if not os.path.isfile(binary):
    sys.exit(f"missing product binary {binary}")

result = subprocess.run([binary, "--selftest"], check=False)
if result.returncode != 0:
    sys.exit(f"{binary} --selftest failed: {result.returncode}")

listener = socket.socket()
listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
listener.bind(("127.0.0.1", args.port))
listener.listen(8)
print(f"dist_terminal {args.product} listening on {args.port}", flush=True)
while True:
    connection, _ = listener.accept()
    connection.close()
