# PLAT-10 / D-58 验证证据：`.local` 裁剪分析（只读）

- 基线：`main@143cefcb`
- 分支：`plat/plat-10-local-trim`（worktree `/tmp/edgec-plat-10/wt`）
- 完整报告：`/home/edge/migration/plat-10-local-trim-analysis-2026-11-30.md`
- 约束：只读分析，未删除任何文件；本文件是分支上唯一新增文件。

## 1. 方法与关键证据

| 检查 | 命令/证据 |
| --- | --- |
| share 结构 | `du -sh .local/*/share`（各 3.0M）；`git ls-files .local/linux-x86_64/share` = 544（man 522 + doc 21 + aclocal 1） |
| share 消费者 | 全仓库 grep（排除 `.local`）：仅 `ci/local-components.json:47` 的 Paho 许可 note 引用 `share/doc/Eclipse Paho C/epl-v20` |
| bin PATH | `scripts/setup_env.sh:36` 与 `.github/workflows/ci.yml:97,117,125` 只导出 `LD_LIBRARY_PATH`，不导出 `.local/bin` |
| edge-cli | 文档 `docs/manuals/secondary_developer_guide.md:48` 指向 `.local/linux-x86_64/bin/edge-cli`；`tests/test_developer_manuals.c:26-30,99,114` 执行该二进制 |
| idlc | `modules/edge_infra/CMakeLists.txt:67-72`、`tests/CMakeLists.txt:805,827-836`；`build.ninja` 有 `…/.local/linux-x86_64/bin/idlc -o …/idl_generated …` |
| libmodbus | 无 `#include <modbus.h>`（排除 `.local`）；无 `find_package(Modbus)`；`build.ninja` 中 `libmodbus` 0 次 |
| 死 Find 模块 | `grep find_package(Modbus|mbedTLS|WAMR)` 无结果 |
| libuv.so | `libuvConfig-noconfig.cmake` 的 `_IMPORT_CHECK_FILES_FOR_libuv::uv` 包含 `libuv.so.1.0.0`，删除会破坏 `find_package(libuv)` |
| 未用静态副本 | `libuv.so/libzlog.a/libpaho-mqtt3c.a/*.la` 在 `build.ninja` 中 0 引用；libuv.so 仍需保留（见上） |

## 2. 候选清单（详见报告第 0 节）

| 批次 | 内容 | 体积 | 文件数 | 结论 |
| --- | --- | --- | --- | --- |
| D | `cmake/FindModbus.cmake`、`FindmbedTLS.cmake`、`FindWAMR.cmake` | ~3K | 3 | 可删 |
| C | `libmodbus.a`、`.la`、`include/modbus`、`share/doc/libmodbus` | ~272K | 约 18 | 可删 |
| A+B | `.local/*/share/man`、`share/aclocal` | ~5.63M | 1046 | 可删；建议保留 `share/doc` 许可文本 |
| E | x86_64 `bin` 除 `idlc`/`edge-cli`：curl、curl-config、wcurl、ddsperf、iwasm、iwasm-2.4.3、zlog-chk-conf | ~2.0M | 7 | 可删 |
| F | aarch64 `bin` 全部 6 项 | 1.8M | 6 | 可删 |
| J | `libzlog.a`、`libpaho-mqtt3c.a`、`*.la` | ~1.6M | 8 | 延后，需 configure 复验 |

必须保留：`bin/edge-cli`（文档 + `test_developer_manuals` 执行）、`bin/idlc`（IDL 生成）、`libuv.so.1.0.0`（CMake import check）、`share/doc` 许可文本（建议）。

合计可删约 **9.7M / 1071 文件**（不含延后项与 share/doc）。

## 3. 删除后验收计划（报告第 8 节）

干净 Release 全产品构建、`-DEDGEC_PRODUCT=iems` 单产品构建、全量 ctest（至少含 `test_developer_manuals` 与 IDL 生成）、`check_sbom.py`、`check_sbom_links.py`、`run_guard_selftest.py`、构建后 `git status` 为空。

## 4. 只读确认

```text
$ git status --porcelain
（未跟踪 docs/evidence/PLAT-10/；本文件提交后为空）
```

未删除/修改 `.local`、`third-party`、`cmake` 或任何构建文件；仅新增本证据文件。

## 5. 残余与限制

1. 未执行删除后的端到端构建；结论基于引用搜索、CMake 配置/链接命令与测试源码。
2. `share/doc` 的取舍涉及许可文本分发策略，建议保留或先迁移到 `docs/third-party-licenses/`。
3. `libzlog.a`/`paho-mqtt3c.a`/`*.la` 的删除需复验 configure（Paho 3c 非必需、libuv.so 必须保留）。
4. `scripts/setup_env.sh:39` 与 AEP 证据中的 `contract-compiler` 路径是陈旧引用（当前 `.local` 无此文件），非裁剪项。
