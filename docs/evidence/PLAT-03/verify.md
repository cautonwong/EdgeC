# PLAT-03 / D-01 D-02 D-58 验证证据：构建事实与单产品构建

- 基线：`main@b4ef3f63`（PLAT-02 已合入）
- 分支：`plat/plat-03-build-truth`（worktree `/tmp/edgec-plat-03/wt`）
- 构建目录：全部新建（`/tmp/edgec-plat-03/build-*`），未复用 main 的 `build/` 缓存
- 结论：默认 `build.sh` 全量构建退出 0，不创建 `/data/apps`，工作树只剩预期改动；`EDGEC_PRODUCT` 单产品模式对 iems/dcu 均 configure+build 成功且目标图不含其它产品可执行文件；未知产品在 configure 阶段报错。

## 1. 五栏规格（本单元）

### 1.1 build.sh 真实性（D-01/D-02）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 默认 `build.sh` 只做构建与既有门禁；wasm 编译与 `/data/apps` 部署仅在显式 `--with-wasm-apps` 下发生；配置使用真实选项名 `ENABLE_WEB_BUILD`；`make-keys` 保留。 |
| 不变量 | 默认路径不得写 `/data/apps`；构建不得改写已跟踪文件（`git status` 为空，忽略项除外）；构建产物只落在 `build/` 等忽略路径。 |
| 可观测输出 | `build.sh` 退出码；`/data/apps` 是否存在；`git status --porcelain`；configure 日志与 1487 个目标的构建日志；架构门禁输出。 |
| 验收判据 | `./build.sh` 退出 0；`/data/apps` 不存在；`git status` 仅本次改动；`Tag consistency check PASSED` 与 `[ARCH-GATE PASS]`。 |
| 非目标 | 不改 CI workflow；不改产品 C 代码；不删除 `make-keys`；不改变默认构建目标集合。 |

### 1.2 单产品构建（D-58）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | `-DEDGEC_PRODUCT=<p>` 时 `CONF_FILE` 默认 `cmd/<p>/prj.conf`（显式 `CONF_FILE` 优先），只加入 `cmd/<p>`，跳过兄弟产品、`tests/`、`fuzz/`；未设置时行为不变。 |
| 不变量 | 合法产品集合 = 拥有 `cmd/<product>/prj.conf` 的目录；单产品构建图不含其它产品可执行文件；产品模式不静默包含测试。 |
| 可观测输出 | configure 的 `Single-product mode: <p> (CONF_FILE=...)`；`ninja -t targets all` 过滤结果；产品二进制路径；未知产品的 CMake Error。 |
| 验收判据 | iems、dcu 各自 configure+build 退出 0；目标图只有自身产品可执行文件；`EDGEC_PRODUCT=bogus` configure 失败；显式 `CONF_FILE` 覆盖默认。 |
| 非目标 | 不裁剪共享模块与平台工具；不改变默认（未设置）构建；不为单产品模式新增测试目标。 |

## 2. 独立期望值推导

- `CMakeLists.txt:16` 定义的是 `option(ENABLE_WEB_BUILD ... ON)`；仓库不存在 `ENABLE_UI` 选项，`-DENABLE_UI=ON` 是未被使用的变量。因此 build.sh 的期望写法是 `-DENABLE_WEB_BUILD=ON`（默认值不变，意图显式）。
- `ls cmd/*/prj.conf` 得到 `dcu iems nexus_lab smart_box`；CMake 用同一 glob 推导合法集合，因此未知值必须在 configure 阶段列出这四个值并失败。
- 单产品期望 `CONF_FILE` 指向 `cmd/<p>/prj.conf`：原默认值是 `cmd/iems/prj.conf`（`CMakeLists.txt` 原第 55 行），产品模式必须按 `EDGEC_PRODUCT` 替换，且 `-DCONF_FILE` 优先。
- 修复前 `build.sh` 第 34-37 行无条件执行 wasm 编译与 `mkdir -p /data/apps`；默认构建的期望是这些行不可达。`/data/apps` 在修复前不存在。
- `scripts/check_architecture_layers.sh` 由 `build.sh` 直接执行，但 git 索引模式是 `100644`；期望是补齐执行位（同类门禁 `check_tag_consistency.sh` 为 `100755`）。

## 3. 变更（file:line）

- `build.sh:10,16-18`：新增 `--with-wasm-apps` 开关。
- `build.sh:38-45`：wasm 编译与 `/data/apps` 写入移入该开关，默认不可达。
- `build.sh:49-51`：删除构建内的 `scripts/format.sh` 调用。原因：clang-format 版本差异会改写 554 个已跟踪文件，使“构建后 git status 干净”不可达；格式化保留为显式开发操作。
- `build.sh:63`：`-DENABLE_UI=ON` → `-DENABLE_WEB_BUILD=ON`。
- `scripts/check_architecture_layers.sh`：模式 `100644` → `100755`（build.sh:71 直接执行）。
- `CMakeLists.txt:4-16`：新增 `EDGEC_PRODUCT` cache 变量、由 `cmd/*/prj.conf` 推导合法集合、未知值 `FATAL_ERROR`。
- `CMakeLists.txt:66-73`：`CONF_FILE` 默认按产品选择；显式 `CONF_FILE` 优先。
- `CMakeLists.txt:289-308`：产品模式只 `add_subdirectory(cmd/${EDGEC_PRODUCT})`；兄弟产品、`tests/`、`fuzz/` 与 `enable_testing()` 仅在默认模式加入；注释说明 tests 无条件链接 `iems_app_lib`。

## 4. 命令与原始输出

### 4.1 默认 `build.sh` 全量构建

```text
$ cd /tmp/edgec-plat-03/wt && ./build.sh; echo exit=$?
...
-- Configuring done (5.2s)
-- Generating done (6.4s)
...
[86/1487] Installing web workspace dependencies (once)...
[378/1487] Building Web UI for smart_box...
...
[1487/1487] Linking C executable tools/edgeos-backup/edgeos-backup
--- [Tag Consistency Check] ---
✅ Tag consistency check PASSED
...
✅ [ARCH-GATE PASS] All Clean Architecture and Consumer-Defined Interface boundaries verified successfully.
exit=0
```

第一次运行在同一位置暴露了被本提交修复的问题（原始输出）：

```text
[1487/1487] Linking C executable tools/edgeos-backup/edgeos-backup
--- [Tag Consistency Check] ---
✅ Tag consistency check PASSED
./build.sh: line 71: /tmp/edgec-plat-03/wt/scripts/check_architecture_layers.sh: Permission denied
```

`scripts/check_architecture_layers.sh` 补执行位后第二次运行退出 0（上）。

默认构建后：

```text
$ ls -d /data/apps
（无输出，目录不存在）
$ git status --porcelain
 M CMakeLists.txt
 M build.sh
M  scripts/check_architecture_layers.sh
```

仅本次改动的 3 个文件，构建产物均在忽略路径。构建出的可执行文件：`build/products/{dcu,iems,smart_box}/bin/`、`build/cmd/{nexus_lab,app-host,edge_mcp_server}/`、`build/tests/`、`build/tools/`。

### 4.2 iems 单产品

```text
$ cmake -S . -B /tmp/edgec-plat-03/build-iems -GNinja -DCMAKE_BUILD_TYPE=Debug \
        -DENABLE_WEB_BUILD=OFF -DEDGEC_PRODUCT=iems
-- [Build] Single-product mode: iems (CONF_FILE=/tmp/edgec-plat-03/wt/cmd/iems/prj.conf)
-- Configuring done (4.9s)
$ ninja -C /tmp/edgec-plat-03/build-iems -j4
...
[513/513] Linking C executable products/iems/bin/iems
```

目标图（过滤产品可执行文件）：

```text
$ ninja -C build-iems -t targets all | grep -E '^(iems|dcu|smart_box|nexus_lab|app-host|edgeos-launcher|edge-mcp-server): '
iems: phony
```

二进制：`build-iems/products/iems/bin/iems`、`build-iems/products/iems/bin/iems-cli`。

### 4.3 dcu 单产品

```text
$ cmake -S . -B /tmp/edgec-plat-03/build-dcu -GNinja -DCMAKE_BUILD_TYPE=Debug \
        -DENABLE_WEB_BUILD=OFF -DEDGEC_PRODUCT=dcu
-- [Build] Single-product mode: dcu (CONF_FILE=/tmp/edgec-plat-03/wt/cmd/dcu/prj.conf)
-- Configuring done (3.8s)
$ ninja -C /tmp/edgec-plat-03/build-dcu -j4
...
[482/482] Linking C executable products/dcu/bin/dcu
```

目标图：

```text
$ ninja -C build-dcu -t targets all | grep -E '^(iems|dcu|smart_box|nexus_lab|app-host|edgeos-launcher|edge-mcp-server): '
dcu: phony
```

二进制：`build-dcu/products/dcu/bin/dcu`。

### 4.4 负例：未知 EDGEC_PRODUCT

```text
$ cmake -S . -B /tmp/edgec-plat-03/build-bad -GNinja -DEDGEC_PRODUCT=bogus; echo exit=$?
CMake Error at CMakeLists.txt:15 (message):
  EDGEC_PRODUCT='bogus' has no cmd/bogus/prj.conf; valid values:
  dcu;iems;nexus_lab;smart_box
exit=1
```

### 4.5 显式 CONF_FILE 优先

```text
$ cmake -S . -B /tmp/edgec-plat-03/build-conf-override -GNinja -DENABLE_WEB_BUILD=OFF \
        -DEDGEC_PRODUCT=iems -DCONF_FILE=/tmp/edgec-plat-03/wt/cmd/dcu/prj.conf
-- [Build] Single-product mode: iems (CONF_FILE=/tmp/edgec-plat-03/wt/cmd/dcu/prj.conf)
```

### 4.6 其它合法产品（configure）

```text
-- [Build] Single-product mode: smart_box (CONF_FILE=.../cmd/smart_box/prj.conf)
-- [Build] Single-product mode: nexus_lab (CONF_FILE=.../cmd/nexus_lab/prj.conf)
```

### 4.7 门禁脚本

```text
$ python3 ci/scripts/check_product_build_graph.py; echo rc=$?
✅ [PRODUCT_BUILD_GRAPH_GUARD] clean.
rc=0
$ python3 ci/scripts/check_ci_gate_parity.py; echo rc=$?
✅ [CI_GATE_PARITY] local runner matches CI (21 arch gates, 4 formal gates)
rc=0
```

### 4.8 选中产品 focused ctest

在默认全量构建目录（`build/`，含测试）按产品过滤：

```text
$ ctest -R 'test_iems' --output-on-failure
100% tests passed, 0 tests failed out of 90
Total Test time (real) = 126.86 sec

$ ctest -R 'test_dcu' --output-on-failure
100% tests passed, 0 tests failed out of 47
Total Test time (real) = 105.02 sec
```

## 5. 单产品模式跳过项（显式记录）

- 跳过 `cmd/` 下的兄弟产品与 `cmd/edgeos-launcher`、`cmd/app-host`、`cmd/edge_mcp_server`：只构建选中产品。
- 跳过 `tests/` 与 `fuzz/`：`tests/CMakeLists.txt` 的 `add_edge_test` 无条件链接 `iems_app_lib`，加入测试会把所有产品拖回构建。该原因同时写在 `CMakeLists.txt:290-293` 注释里；单产品模式没有 ctest 目标，focused ctest 在默认全量构建中执行（4.8）。
- 单产品证据使用 `-DENABLE_WEB_BUILD=OFF` 以隔离产品裁剪逻辑；默认值仍为 ON，默认全量构建已实际执行 web 构建（4.1）。共享模块与平台工具（examples/tools）在单产品模式保留，它们不引用产品目标。

## 6. 残余

1. `.github/workflows/ci.yml:327` 仍传 `-DENABLE_UI=ON`（未使用变量，CMake 默认 `ENABLE_WEB_BUILD=ON`，行为不变）。本任务范围是 `build.sh`，未改 CI workflow。
2. 单产品模式仍编译全部共享模块与 examples/tools，只裁剪 `cmd/` 产品、tests、fuzz；这是“构建目标图不含其它产品可执行文件”的最小实现，不追求最小依赖闭包。
3. 默认 `build.sh` 的 CPack/包验证段未在本次运行（未传 `--package`）；该段逻辑未改。

## 7. 复现

```bash
cd /tmp/edgec-plat-03/wt
./build.sh                                   # 默认全量；应 exit 0，且 /data/apps 不存在
cmake -S . -B /tmp/edgec-plat-03/repro-iems -GNinja -DCMAKE_BUILD_TYPE=Debug \
      -DENABLE_WEB_BUILD=OFF -DEDGEC_PRODUCT=iems && ninja -C /tmp/edgec-plat-03/repro-iems
cmake -S . -B /tmp/edgec-plat-03/repro-dcu -GNinja -DCMAKE_BUILD_TYPE=Debug \
      -DENABLE_WEB_BUILD=OFF -DEDGEC_PRODUCT=dcu && ninja -C /tmp/edgec-plat-03/repro-dcu
cmake -S . -B /tmp/edgec-plat-03/repro-bad -DEDGEC_PRODUCT=bogus        # 应失败
cd build && ctest -R 'test_iems' && ctest -R 'test_dcu'
```
