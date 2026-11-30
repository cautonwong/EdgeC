# PLAT-15 / D-58 验证证据：`.local` J 组裁剪

- 基线：`main@fad9dcc9`
- 分支：`plat/plat-15-local-j`（worktree `/tmp/edgec-plat-15/wt`）
- 范围：`libzlog.a`、`libpaho-mqtt3c.a`、`libcurl.la`（两 arch）；保留 `.so` 与 `share/doc` 许可文本。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 只删除无构建/链接/测试/文档引用的静态库与 libtool 元数据；`find_package` 仍能解析，产品仍链接 `.so`/`3a`。 |
| 不变量 | `libzlog.so*`、`libpaho-mqtt3a.a`、`libcurl.a`、`share/doc` 许可文本保留；SBOM 12 组件与链接集 10 项不变；构建不改写跟踪文件。 |
| 可观测输出 | 删除前后 `du`/tracked 计数；CMakeCache 的 `ZLOG_LIBRARY`、`PAHOMQTT_*_LIBRARY`；configure/build 退出码；SBOM/links rc。 |
| 验收判据 | configure rc=0 且 `ZLOG_LIBRARY` 指向 `.so`、`PAHOMQTT_C_LIBRARY=NOTFOUND`；`edge_infra`/`mqtt_transport` 构建成功；后续全量 Release + iems + ctest + SBOM + git status 全绿。 |
| 非目标 | 不动 `.so`/`3a`/许可文本；不改变 Find 模块逻辑。 |

## 2. 逐项引用分析

| 文件 | 引用检查 | 结论 |
| --- | --- | --- |
| `libzlog.a`（494K/529K） | `Findzlog.cmake` `find_library(NAMES zlog)` 在 `.so` 存在时解析 `.so`；`build.ninja` 0 引用；仓库内仅 PLAT-11 历史证据文档提到 | 可删 |
| `libpaho-mqtt3c.a`（326K/350K） | `FindPahoMQTT.cmake:18` 查找但 `find_package_handle_standard_args` 只要求 `PAHOMQTT_AS_LIBRARY`+include；`build.ninja` 0 引用；链接只用 `3a` | 可删（C 库为可选变量） |
| `libcurl.la`（921B×2） | libtool 元数据，CMake `FindCURL` 用 `find_library`/`find_path`；`build.ninja` 0 引用 | 可删 |

## 3. 删除前后

```text
$ du -sh .local
39M     .local      # 删除前
38M     .local      # 删除后（6 文件，约 1.7M）

$ git ls-files .local | wc -l
581 → 575
$ git status --porcelain
6 个 D（两 arch 的 libzlog.a / libpaho-mqtt3c.a / libcurl.la）
```

## 4. configure 与构建实验（删除后，/tmp 新目录）

```text
$ cmake -S . -B /tmp/edgec-plat-15/exp-build -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
-- Configuring done (2.5s)
configure_exit=0

PAHOMQTT_AS_LIBRARY=…/.local/linux-x86_64/lib/libpaho-mqtt3a.a
PAHOMQTT_C_LIBRARY=PAHOMQTT_C_LIBRARY-NOTFOUND      # 可选，configure 不失败
ZLOG_LIBRARY=…/.local/linux-x86_64/lib/libzlog.so   # 解析到 .so

$ ninja -C …/exp-build edge_infra mqtt_transport -j4
[99/99] Linking C static library modules/edge_infra/libedge_infra.a
build_exit=0
```

SBOM 与链接守卫：

```text
$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 12 third-party component(s) have license entries.
sbom_rc=0
$ python3 ci/scripts/check_sbom_links.py --root . --linked-libs /tmp/edgec-plat-07/linked-libs.txt
✅ [SBOM_LINKS] 10 linked artifact(s) are declared in the SBOM manifests.
links_rc=0
```

`exp-build/build.ninja` 中 `libzlog.a`/`libpaho-mqtt3c.a`/`libcurl.la` 引用均为 0。

## 5. 全量验收（verifier 独立电池，分支 tip `fb12dd03`）

以下数字由 verifier 在 `/tmp/edgec-plat15`（worktree 内 `build-release`）独立执行，不是本 worktree 的运行结果：

```text
Release 全产品构建：1490/1490，exit 0
check_build_warnings.py：rc=0（0 条债务）
ctest --test-dir build-release -E '^app_platform_e2e$' -j4：441/441 passed, 0 failed
run_guard_selftest.py：rc=0
check_sbom.py：rc=0（12 组件）
check_dependencies.py：rc=0
check_sbom_links.py：rc=0（10 项链接集全部已声明）
check_doc_references.py：rc=0
构建后 git status --porcelain：空
iems 单产品：configure Single-product mode rc=0；build 515/515，exit 0
```

链接集生成命令（在包含构建目录的仓库内）：

```bash
ninja -C build-release -t commands \
  | grep -oE '\.local/[^ "]*/lib/[^ "]+\.(a|so(\.[0-9.]+)?)' \
  | xargs -n1 basename | sort -u > build-release/linked-libs.txt
python3 ci/scripts/check_sbom_links.py --root . --linked-libs build-release/linked-libs.txt
```

注意：不带 `--linked-libs` 时脚本读取 `<root>/linked-libs.txt`，仓库根没有该文件会 rc=1；上表使用生成文件。

## 6. 残余

1. `PAHOMQTT_C_LIBRARY` 变为 NOTFOUND；当前无人使用同步 C 库。若未来需要，恢复 `libpaho-mqtt3c.a` 或改用 3a。
2. `libzlog.a` 删除后仅保留 `.so`；若需要静态链接 zlog，需恢复并调整链接。
3. 全量构建/ctest 已由 verifier 独立电池在 `fb12dd03` 跑完（1490/1490、441/441）；本 worktree 的实验只覆盖 configure 与 edge_infra/mqtt_transport 链接路径。
