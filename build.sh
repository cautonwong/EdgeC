#!/bin/bash
set -e

# Load shared environment
source "$(dirname "$0")/scripts/setup_env.sh"

# 参数解析
DO_PACKAGE=false
FORCE_CONF=false
for arg in "$@"; do
    if [ "$arg" == "--package" ]; then
        DO_PACKAGE=true
    elif [ "$arg" == "--configure" ] || [ "$arg" == "-c" ]; then
        FORCE_CONF=true
    fi
done

# ==============================================================================
# make-keys: 生成 RSA 签名密钥对 (WASM 签名链)
# ==============================================================================
if [ "$1" == "make-keys" ]; then
    KEYS_DIR="$PROJECT_ROOT/keys"
    mkdir -p "$KEYS_DIR"
    PRIV="$KEYS_DIR/edgec_signing_private.pem"
    PUB="$KEYS_DIR/edgec_signing_public.pem"
    openssl genrsa -out "$PRIV" 2048
    openssl rsa -in "$PRIV" -pubout -out "$PUB"
    echo "=== Keys generated ==="
    echo "  Private: $PRIV"
    echo "  Public:  $PUB"
    exit 0
fi

echo "=== [1/3] Building Native (x86_64) ==="

# 格式化是显式的开发操作（scripts/format.sh），不是构建步骤：
# clang-format 版本差异会改写已跟踪文件，让构建后的 git status 变脏。
# 构建不得改写已跟踪文件（见 AGENTS.md 的规则→执行者表）。

mkdir -p build
cd build

# 自动选择生成器 (优先 Ninja)
GENERATOR=""
if command -v ninja >/dev/null 2>&1; then
    GENERATOR="-GNinja"
fi

if [ ! -f "CMakeCache.txt" ] || [ "$FORCE_CONF" = true ]; then
    cmake .. $GENERATOR -DCMAKE_BUILD_TYPE=Debug -DENABLE_WEB_BUILD=ON
fi
cmake --build . -j$(nproc)

# [Clean Architecture] 架构防腐与层级隔离门禁
"$PROJECT_ROOT/scripts/check_architecture_layers.sh"

# [Nexus] Removed automatic ctest execution from build.sh to allow isolated integration testing.

# ==============================================================================
# 2. 原生打包 (可选)
# ==============================================================================
if [ "$DO_PACKAGE" = true ]; then
    echo "=== [2/3] Packaging Native (x86_64) ==="
    cmake --build . --target package
fi

# ==============================================================================
# 3. 交叉编译打包 (可选 - aarch64)
# ==============================================================================
if [ "$DO_PACKAGE" = true ]; then
    echo "=== [3/3] Cross-Packaging (aarch64) ==="
    cd "$PROJECT_ROOT"
    mkdir -p build_arm64 && cd build_arm64

    cmake .. $GENERATOR -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64-linux-gnu.cmake \
             -DCMAKE_BUILD_TYPE=Release
    cmake --build . -j$(nproc)
    cmake --build . --target package
    echo "=== Multi-platform Packaging Complete ==="

    # ==============================================================================
    # 4. 包验证
    # ==============================================================================
    cd "$PROJECT_ROOT/build"
    if [ -d "pkg_verify" ]; then rm -rf pkg_verify; fi
    mkdir -p pkg_verify
    LATEST_PKG=$(ls EdgeOS-*-Linux-x86_64.tar.gz 2>/dev/null | head -n 1)
    if [ -z "$LATEST_PKG" ] || [ ! -f "$LATEST_PKG" ]; then
        echo "[FATAL] No x86_64 package found in $PROJECT_ROOT/build"
        exit 1
    fi
    tar -xf "$LATEST_PKG" -C pkg_verify
    IEMS_BIN=$(find pkg_verify -type f -path '*/bin/iems' | head -n 1)
    if [ -z "$IEMS_BIN" ]; then
        echo "[FATAL] Package is missing bin/iems"
        exit 1
    fi
    ldd "$IEMS_BIN" | grep "libzlog" || (echo "[FATAL] Package dependency missing!" && exit 1)
    echo "[CPack] Local package verified successfully."
fi
