#!/usr/bin/env bash
# WebUI 平台用例的验收入口（W1-03：真实 edge-webd + 真实 dcu/iems 产品进程）。
#
#   ./acceptance/run_webui.sh
#
# 与旧版本的区别：不再起 web/mock-server。这里拉起的是一条真实链路：
#   iems/dcu 产品进程（host test 壳，仅本机 UDS 管理面）
#     -> 单个 Go edge-webd（TLS/AuthN/RBAC/CSRF/静态 WebUI/WS）
#     -> Playwright real_stack.spec.ts（真实浏览器 + 真实 HTTP）
#
# 环境变量：
#   TESTPLATFORM  平台仓库路径（缺省依次找 ../test-platform、/workspaces/test-platform）
#   PYTHON        解释器（缺省用平台的 .venv/bin/python，没有就问 python3）
#   EDGEC_BUILD_DIR  产品构建根（缺省 build/，再缺省 W1-03 的标准 /tmp 构建目录）
#   EDGE_WEBD_BIN  edge-webd 二进制（缺省从 go/cmd/edge-webd 现场构建）
#   TESTPLATFORM_SKIP_PIN=1  不校验 acceptance/testplatform.sha
#
# 退出码：0 合格 / 1 Playwright 不合格 / 2 测试无效 / 4 环境错误。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"

_find_platform() {
    if [[ -n "${TESTPLATFORM:-}" ]]; then echo "$TESTPLATFORM"; return; fi
    for candidate in "$ROOT/../test-platform" "/workspaces/test-platform" "/home/edge/test-platform"; do
        [[ -f "$candidate/tests_web/conftest.py" ]] && { echo "$candidate"; return; }
    done
    echo ""
}

PLATFORM="$(_find_platform)"
if [[ -z "$PLATFORM" ]]; then
    echo "找不到 test-platform:设 TESTPLATFORM=<平台仓库路径>" >&2
    exit 4
fi
PLATFORM="$(cd "$PLATFORM" && pwd)"
PYTHON="${PYTHON:-$PLATFORM/.venv/bin/python}"
[[ -x "$PYTHON" ]] || PYTHON="$(command -v python3)"

PIN="$(sed -n 's/^\([0-9a-f]\{7,40\}\)$/\1/p' "$HERE/testplatform.sha" 2>/dev/null | head -1)"
HAVE="$(git -C "$PLATFORM" rev-parse HEAD 2>/dev/null || echo unknown)"
if [[ -n "$PIN" && "${TESTPLATFORM_SKIP_PIN:-0}" != 1 && "$HAVE" != unknown ]]; then
    if [[ "$HAVE" != "$PIN"* && "$PIN" != "$HAVE"* ]]; then
        echo "平台版本不对:锁的 ${PIN:0:12},拿到 ${HAVE:0:12}" >&2
        exit 4
    fi
fi

if ! command -v node >/dev/null 2>&1; then
    echo "缺 node" >&2
    exit 4
fi
if ! (cd "$ROOT/web" && node -e "require.resolve('@playwright/test')") >/dev/null 2>&1; then
    echo "缺 web 依赖：先 cd web && npm ci" >&2
    exit 4
fi

BUILD="${EDGEC_BUILD_DIR:-$ROOT/build}"
if [[ ! -x "$BUILD/products/iems/bin/iems" || ! -x "$BUILD/products/dcu/bin/dcu" ]]; then
    for candidate in /tmp/edgec-build/w1-03-single-management-plane/release; do
        if [[ -x "$candidate/products/iems/bin/iems" && -x "$candidate/products/dcu/bin/dcu" ]]; then
            BUILD="$candidate"
            break
        fi
    done
fi
if [[ ! -x "$BUILD/products/iems/bin/iems" || ! -x "$BUILD/products/dcu/bin/dcu" ]]; then
    echo "找不到真实产品二进制：EDGEC_BUILD_DIR=$BUILD 下缺 iems/dcu" >&2
    exit 4
fi

RUN="$ROOT/reports/acceptance/webui"
rm -rf "$RUN"
mkdir -p "$RUN"

WEBD_BIN="${EDGE_WEBD_BIN:-$RUN/edge-webd}"
if [[ ! -x "$WEBD_BIN" ]]; then
    echo "构建 edge-webd…"
    (cd "$ROOT/go" && go build -o "$WEBD_BIN" ./cmd/edge-webd) || {
        echo "edge-webd 构建失败" >&2
        exit 4
    }
fi

# WebUI 用例走真实操作员 /api/v1/control；显式开启该写入口（默认关闭）。
export IEMS_REST_CONTROL=1
export IEMS_RUN_DIR="$RUN/iems-run"
export DCU_RUN_DIR="$RUN/dcu-run"
export IEMS_BIN="$BUILD/products/iems/bin/iems"
export DCU_BIN="$BUILD/products/dcu/bin/dcu"
export EDGEC_BUILD_DIR="$BUILD"
mkdir -p "$IEMS_RUN_DIR" "$DCU_RUN_DIR"

PIDS=()
cleanup() {
    local code=$?
    for pid in "${PIDS[@]:-}"; do
        [[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
    done
    sleep 0.5
    for pid in "${PIDS[@]:-}"; do
        [[ -n "$pid" ]] && kill -9 "$pid" 2>/dev/null || true
    done
    exit "$code"
}
trap cleanup EXIT INT TERM

echo "平台: $PLATFORM"
echo "构建: $BUILD"
echo "运行: $RUN"

# 1. 真实 iEMS 产品进程（host test 壳：假从站 + 真实 sqlite + 真实产品）
(
    cd "$ROOT/acceptance/iems"
    PYTHONPATH="$PLATFORM/src${PYTHONPATH:+:$PYTHONPATH}" EDGE_UDS_SOCK="$RUN/iems.sock" \
        exec "$PYTHON" iems_product.py --port 18081 >"$RUN/iems.log" 2>&1
) &
PIDS+=("$!")

# 2. 真实 DCU 产品进程
(
    cd "$ROOT/acceptance/dcu"
    PYTHONPATH="$PLATFORM/src${PYTHONPATH:+:$PYTHONPATH}" EDGE_UDS_SOCK="$RUN/dcu.sock" \
        exec "$PYTHON" dcu_product.py --port 18082 --keep-alive >"$RUN/dcu.log" 2>&1
) &
PIDS+=("$!")

"$PYTHON" - "$RUN/iems.sock" "$RUN/dcu.sock" <<'PY'
import os, sys, time
deadline = time.time() + 90
for sock in sys.argv[1:]:
    while not os.path.exists(sock):
        if time.time() > deadline:
            sys.exit(f"产品 UDS 未出现: {sock}")
        time.sleep(0.2)
PY

# 3. 真实 edge-webd：两个产品实例，同一份二进制、各自的 UDS 与静态 WebUI
"$WEBD_BIN" --uds "$RUN/iems.sock" --listen 127.0.0.1:18091 --insecure-loopback \
    --www "$ROOT/web/products/iems/dist" --auth-store "$ROOT/acceptance/edge-webd-auth.json" \
    >"$RUN/edge-webd-iems.log" 2>&1 &
PIDS+=("$!")
"$WEBD_BIN" --uds "$RUN/dcu.sock" --listen 127.0.0.1:18092 --insecure-loopback \
    --www "$ROOT/web/products/dcu/dist" --auth-store "$ROOT/acceptance/edge-webd-auth.json" \
    >"$RUN/edge-webd-dcu.log" 2>&1 &
PIDS+=("$!")

for port in 18091 18092; do
    ok=0
    for _ in $(seq 1 150); do
        if curl -fsS "http://127.0.0.1:$port/api/v1/system/info" >/dev/null 2>&1; then
            ok=1
            break
        fi
        sleep 0.2
    done
    if [[ "$ok" != 1 ]]; then
        echo "edge-webd :$port 未就绪" >&2
        tail -40 "$RUN/edge-webd-iems.log" "$RUN/edge-webd-dcu.log" >&2 || true
        exit 2
    fi
done

# 4. 真实浏览器 E2E
set +e
(
    cd "$ROOT/web"
    EDGE_WEBUI_REAL=1 \
    EDGE_WEBUI_IEMS_URL="http://127.0.0.1:18091" \
    EDGE_WEBUI_DCU_URL="http://127.0.0.1:18092" \
        npx playwright test --project=real-iems --reporter=list
)
code=$?
set -e

echo
echo "证据: $RUN"
if [[ "$code" -eq 0 ]]; then
    echo "真实栈 WebUI 验收: PASS"
else
    echo "真实栈 WebUI 验收: FAIL ($code)" >&2
fi
exit "$code"
