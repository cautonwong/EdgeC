# PLAT-06 / D-58 第 1 步验证证据：open62541 裁剪

- 基线：`main@818ac482`
- 分支：`plat/plat-06-open62541-trim`（worktree `/tmp/edgec-plat-06/wt`）
- 验收基线：先合并 `main@e86abf4d`（merge commit `5545d313`，带入 PLAT-03 的 `EDGEC_PRODUCT`），全量验收在合并 tip 上执行。
- 变更：删除 `third-party/open62541/tests` 与 `third-party/open62541/examples`；`third-party/CMakeLists.txt` 显式 FORCE OFF 上游 fuzzing/interop 选项。未动 `doc/`、`.local`、TLA jar、告警夹具。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 仓库不再携带 open62541 的 tests/examples；构建仍能以既有选项配置并产出 `libopen62541.a`；fuzzing/interop 选项被强制关闭，不能引用已删目录。 |
| 不变量 | `doc/` 保留（上游 configure 期无条件读取）；`src/include/plugins/arch/deps`、`tools/{cmake,schema,nodeset_compiler}` 保留；`third-party.json` 的 open62541 条目路径与许可不变。 |
| 可观测输出 | `du -sh` 与受跟踪文件数变化；CMakeCache 的 `UA_BUILD_*` 值；`libopen62541.a` 构建结果；`check_sbom.py` 退出码；全量构建与 ctest。 |
| 验收判据 | 干净 Release 全产品构建与 iems 单产品构建成功；open62541 相关 ctest 通过；`check_sbom.py` rc=0；`git status` 仅本次改动。 |
| 非目标 | 不删 `doc/`；不动 `.local`/TLA jar/告警夹具；不改变产品代码与构建默认值；不做后续供应链裁剪。 |

## 2. 变更

| 文件 | 变更 |
| --- | --- |
| `third-party/open62541/tests/` | 删除（1657 个受跟踪文件） |
| `third-party/open62541/examples/` | 删除（103 个受跟踪文件） |
| `third-party/CMakeLists.txt:48-55` | 新增 `UA_BUILD_FUZZING`、`UA_BUILD_FUZZING_CORPUS`、`UA_BUILD_OSS_FUZZ`、`UA_BUILD_INTEROP_TESTS` 的 `CACHE BOOL "" FORCE` 关闭，注释说明 tests/examples 不再 vendored |

上游选项名取自 `third-party/open62541/CMakeLists.txt:453-473`；引用点：`:1113`（fuzzing→`tests/fuzz/custom_memory_manager.c`）、`:1634-1657`（unit tests/interop/fuzz 子目录）。

## 3. 删除前后数字

```text
$ du -sh third-party/open62541
29M     third-party/open62541
$ git ls-files third-party/open62541 | wc -l
2141
$ git ls-files third-party/open62541/tests third-party/open62541/examples | wc -l
1760

$ git rm -r third-party/open62541/tests third-party/open62541/examples

$ du -sh third-party/open62541
15M     third-party/open62541
$ git ls-files third-party/open62541 | wc -l
381
```

删除 1760 个文件；目录体积 29M → 15M。

## 4. 小构建实验（删除后，/tmp 新 build 目录）

```text
$ cmake -S . -B /tmp/edgec-plat-06/exp-build -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
-- Configuring done (2.3s)
-- Generating done (1.2s)
configure_exit=0
$ ninja -C /tmp/edgec-plat-06/exp-build open62541 -j4
[83/83] Linking C static library bin/libopen62541.a
build_exit=0
```

强制选项生效（CMakeCache）：

```text
UA_BUILD_FUZZING:BOOL=OFF
UA_BUILD_FUZZING_CORPUS:BOOL=OFF
UA_BUILD_INTEROP_TESTS:BOOL=OFF
UA_BUILD_OSS_FUZZ:BOOL=OFF
```

SBOM 门禁：

```text
$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 7 third-party component(s) have license entries.
sbom_rc=0
```

## 5. 全量验收（CPU 信号后补跑）

分支原基于 `818ac482`（早于 PLAT-03），不含 `EDGEC_PRODUCT`；为在最终合入树上验收，先合并当前 main `e86abf4d` 得到 merge commit `5545d313`，再在合并 tip 上重跑：

```text
$ cmake -S . -B /tmp/edgec-plat-06/build-release-merged -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
-- Configuring done (1.9s)
$ ninja -C /tmp/edgec-plat-06/build-release-merged -j4
[1485/1485] Linking C executable tools/edgeos-backup/edgeos-backup
release2_exit=0

$ cmake -S . -B /tmp/edgec-plat-06/build-iems-merged -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF -DEDGEC_PRODUCT=iems
-- [Build] Single-product mode: iems (CONF_FILE=…/cmd/iems/prj.conf)
-- Configuring done (1.8s)
$ ninja -C /tmp/edgec-plat-06/build-iems-merged -j4
[513/513] Linking C executable products/iems/bin/iems
iems_build_exit=0
```

目标图（iems 单产品）：`ninja -t targets all | grep -E '^(iems|dcu|smart_box|nexus_lab|app-host|edgeos-launcher|edge-mcp-server): '` → 仅 `iems: phony`。

open62541 相关 ctest（默认全量构建目录）：

```text
$ ctest -R 'test_uns_sparkplug_opcua|test_iems_config_loader' --output-on-failure
4/4 Test #404: test_uns_sparkplug_opcua ...........   Passed
100% tests passed, 0 tests failed out of 4
ctest_exit=0
```

构建后 `git status --porcelain` 为空；合并 tip 上 `du -sh third-party/open62541` = 15M，`git ls-files third-party/open62541` = 381。

（合入 main 前的 `51ddffb5` 也跑过一次全新 Release 全产品构建：1483/1483、exit 0；合并后结果如上。）

## 6. 残余

1. `doc/`（4.0M）保留：上游 `CMakeLists.txt:1626` 无条件 `add_subdirectory(doc)`，configure 期 `file(COPY doc/*)` 与 `configure_file(doc/conf.py)`，删除需改上游文件。
2. 上游升级/打补丁后需重新执行 tests/examples 裁剪；`ci/third-party.json` 的 tarball SHA 仍是回滚依据。
3. fuzzing 与 interop 测试在本仓库不可用（选项被强制关闭）；当前 CI 未使用。
4. `.local`、TLA jar、告警夹具按 PLAT-05 顺序留给后续步骤。
