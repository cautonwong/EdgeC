# PLAT-05 / D-58 验证证据：供应链审计（只读）

- 基线：`main@818ac482`
- 分支：`plat/plat-05-supply-audit`（worktree `/tmp/edgec-plat-05/wt`）
- 约束：只读审计，仓库内未删除/修改任何文件（本文件除外）；open62541 裁剪实验在 `/tmp` 副本执行。
- 完整报告：`/home/edge/migration/plat-05-d58-supply-chain-audit.md`

## 1. 审计范围与方法

| 项 | 方法 |
| --- | --- |
| `.local` | `du`、`git ls-files` 计数、CMake `CMAKE_PREFIX_PATH`/`Find*.cmake`、`CMakeCache.txt` 解析路径、`ninja -t commands iems/dcu` 链接集 |
| `third-party/open62541` | `third-party/CMakeLists.txt` 强制选项、上游 `CMakeLists.txt` 的 `add_subdirectory` 守卫、`/tmp` 副本删除 `tests/`+`examples/` 后 configure+build |
| TLA jar | `formal/tools/README.md`、`formal/manifest/iems.tsv`、`ci/scripts/formal_tools.sh` |
| 告警夹具 | `tests/CMakeLists.txt:915-923`、`tests/test_iems_alarm_registry.c:204-211` |
| 11 个 find_package | 顶层 `CMakeLists.txt:29-38,46` + 各模块 `target_link_libraries` 消费者 |
| Python bootstrap | `CMakeLists.txt:58-93`、`scripts/setup_env.sh`、`requirements.txt`、仓库 import 普查 |
| SBOM | `ci/scripts/check_sbom.py` 实跑 + 链接集对比 |

## 2. 关键原始输出

### 2.1 体积与文件数

```text
$ du -sh .local third-party/open62541 formal/tools/tla2tools.jar tests/fixtures/alarm_def.json
49M	.local
29M	third-party/open62541
4.4M	formal/tools/tla2tools.jar
3.1M	tests/fixtures/alarm_def.json

$ git ls-files .local | wc -l
1660
$ git ls-files .local/linux-x86_64/share .local/linux-aarch64/share | wc -l
1088
$ git ls-files .local/linux-x86_64/bin .local/linux-aarch64/bin | wc -l
15
$ git ls-files third-party/open62541/tests | wc -l
1657
$ git ls-files third-party/open62541/examples | wc -l
103
```

`.local` 子目录：x86_64 = bin 6.0M / include 3.6M / lib 18M / share 3.0M（847 文件）；aarch64 = bin 1.8M / include 3.5M / lib 9.7M / share 3.0M（813 文件）。

### 2.2 依赖解析与链接集

```text
$ grep … /tmp/edgec-plat-03/wt/build/CMakeCache.txt
CURL_LIBRARY=…/​.local/linux-x86_64/lib/libcurl.a
QUICKJS_LIBRARY=…/​.local/linux-x86_64/lib/libquickjs.a
ZLOG_LIBRARY=…/​.local/linux-x86_64/lib/libzlog.so
SQLITE3_LIBRARY=…/​.local/linux-x86_64/lib/libsqlite3.a
PAHOMQTT_AS_LIBRARY=…/​.local/linux-x86_64/lib/libpaho-mqtt3a.a
cJSON_DIR/cmocka_DIR/libuv_DIR/iwasm_DIR=…/​.local/linux-x86_64/lib/cmake/*
OPENSSL_CRYPTO_LIBRARY=/usr/lib/x86_64-linux-gnu/libcrypto.so

$ ninja -t commands iems | tail -1 | grep .local/…
libcjson.a libcurl.a libddsc.so libiwasm.a libpaho-mqtt3a.a libquickjs.a
libsqlite3.a libuv.a libzlog.so
```

`.local/bin/idlc` 被 `modules/edge_infra/CMakeLists.txt:67` 与 `tests/CMakeLists.txt:825,1330` 使用；`edge-cli`/`curl`/`iwasm`/`ddsperf` 等二进制在仓库内无构建/测试引用（测试用 `go run ./cmd`，`tests/test_dds_cli_diagnostics.c:43`）。

### 2.3 open62541 裁剪实验（/tmp 副本，未动仓库）

```text
$ cp -a third-party/open62541 /tmp/edgec-plat-05/open62541-pruned
$ rm -rf …/open62541-pruned/tests …/open62541-pruned/examples
$ cmake -S …/open62541-pruned -B …/open62541-pruned-build -GNinja \
    -DCMAKE_BUILD_TYPE=Release -DUA_ENABLE_AMALGAMATION=OFF \
    -DUA_ENABLE_HISTORIZING=OFF -DUA_ENABLE_PUBSUB=OFF \
    -DUA_ENABLE_ENCRYPTION=OFF -DUA_NAMESPACE_ZERO=REDUCED \
    -DUA_BUILD_EXAMPLES=OFF -DUA_BUILD_TOOLS=OFF -DUA_BUILD_UNIT_TESTS=OFF
-- Configuring done (6.2s)
configure_exit=0
$ ninja -C …/open62541-pruned-build open62541
[83/83] Linking C static library bin/libopen62541.a
build_exit=0
```

日志：`/tmp/edgec-plat-05/open62541-pruned-configure.log`、`/tmp/edgec-plat-05/open62541-pruned-build.log`。

### 2.4 SBOM 与 Python bootstrap

```text
$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 7 third-party component(s) have license entries.
sbom_rc=0

$ python3 -c "import kconfiglib"
ModuleNotFoundError: No module named 'kconfiglib'
$ command -v defconfig genconfig
（无输出）
```

`requirements.txt` 15 个包未锁版本；仓库 import 普查：pytest 25 文件、requests 5、PyYAML 4、numpy 1；未发现 pyserial/gurux-dlms/pymodbus/tenacity/pydantic/marshmallow 的 import。

## 3. 结论摘要

- **可裁**：
  - open62541 `tests/`+`examples/`：15.1M / 1760 文件（实验证明 configure+build 成功）；另有约 0.4M 的 tools 子目录与 `.github`。
  - `.local` 两个 arch 的 `share/`：6.0M / 1088 文件；未引用 `bin/`（保留 x86_64 `idlc`）：~7.2M / 14 文件；`libmodbus.a` 与 3 个死 Find 模块。
- **保留**：`.local/linux-{x86_64,aarch64}/{include,lib}`（~35.9M）、open62541 `doc/`（配置期无条件读取）、TLA jar（formal 门禁、哈希固定）、告警夹具（真实计数测试）。
- **需修（正确性，不是体积）**：SBOM 只声明 7 个组件，实际链接集还缺 curl、QuickJS、iwasm、SQLite3、Paho MQTT 与系统 OpenSSL；Python bootstrap 在 configure 期联网安装 15 个未锁版本包，其中多数无引用。

## 4. 残余与限制

1. 未删除仓库文件；`.local` 裁剪为引用分析 + CMakeCache/链接命令推断，未执行删除后的端到端构建。
2. 未运行 CPack `--package`，打包产物在裁剪后的行为未验证。
3. `.local` 预构建库没有来源/许可清单绑定，回滚只能依赖 git。
4. 11 个 `find_package REQUIRED` 在单产品模式仍全部必需；按产品收敛依赖属后续模块级开关工作。

## 5. 复现

```bash
cd /tmp/edgec-plat-05/wt
du -sh .local third-party/open62541 formal/tools/tla2tools.jar tests/fixtures/alarm_def.json
git ls-files .local | wc -l
python3 ci/scripts/check_sbom.py --root .
# open62541 裁剪实验见第 2.3 节命令
```
