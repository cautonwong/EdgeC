# PLAT-11 / D-58 验证证据：`.local` 低风险裁剪执行

- 基线：`main@7b4400d2`
- 分支：`plat/plat-11-local-trim`（worktree `/tmp/edgec-plat-11/wt`）
- 依据：`/home/edge/migration/plat-10-local-trim-analysis-2026-11-30.md` 的 A/B/C/D/E/F 批次
- 未动：`edge-cli`、`idlc`、`libuv.so.1.0.0`、`share/doc`（许可文本）；J 组（`libzlog.a`/`paho3c`/`*.la`）继续 hold。

## 1. 五栏规格（本单元）

| 栏 | 内容 |
| --- | --- |
| 业务规则 | 删除 PLAT-10 判定为低风险、无消费者的 `.local` 文件与死 Find 模块；保留有文档/测试/构建依赖的项。 |
| 不变量 | `find_package` 11 项仍可解析；`idlc` 仍可生成 IDL；`edge-cli` 仍在原路径；`libuv.so.1.0.0` 仍存在；SBOM 12 组件与链接集 10 项不变；构建不改写跟踪文件。 |
| 可观测输出 | `.local` 体积与 tracked 计数；1082 个删除文件；configure/构建/SBOM/ctest 退出码；`git status`。 |
| 验收判据 | configure 成功；小构建（open62541/edge_infra/test_developer_manuals）成功；后续全量 Release + iems 单产品 + ctest + check_sbom + git status 全绿。 |
| 非目标 | 不删 `edge-cli`/`idlc`/`libuv.so`/`share/doc`；不删 J 组；不改代码/清单/构建逻辑。 |

## 2. 删除清单（1082 文件）

| 批次 | 删除内容 | 文件数 |
| --- | --- | --- |
| D | `cmake/FindModbus.cmake`、`FindmbedTLS.cmake`、`FindWAMR.cmake` | 3 |
| C | `libmodbus.a`/`.la`/`pkgconfig/libmodbus.pc`（两 arch）、`include/modbus/`（两 arch）、`share/doc/libmodbus/`（两 arch） | 15 |
| A+B | `.local/*/share/man`（522×2）、`.local/*/share/aclocal`（1×2） | 1046 |
| E | x86_64 `bin/`：curl、curl-config、wcurl、ddsperf、iwasm、iwasm-2.4.3、zlog-chk-conf | 7 |
| F | aarch64 `bin/` 全部 6 项 | 6 |
| 合计 | | 1082（`.local` 1079 + cmake 3） |

## 3. 删除前后数字

```text
$ du -sh .local
49M     .local          # 删除前
39M     .local          # 删除后

$ git ls-files .local | wc -l
1660                    # 删除前
581                     # 删除后

$ git ls-files .local/linux-x86_64/share .local/linux-aarch64/share | wc -l
1088 → 36               # 仅保留 share/doc（含 libuv/Paho/libmodbus 已删，剩余 18×2）

$ git ls-files .local/linux-x86_64/bin .local/linux-aarch64/bin | wc -l
15 → 2                  # 仅 edge-cli、idlc（均 x86_64）

$ git diff --cached --stat | tail -1
1082 files changed, 100451 deletions(-)
```

保留检查：

```text
.local/linux-x86_64/bin/edge-cli
.local/linux-x86_64/bin/idlc
.local/linux-x86_64/lib/libuv.so.1.0.0
.local/linux-x86_64/share/doc/Eclipse Paho C/epl-v20   # 许可文本仍在
```

## 4. 配置与小构建实验（删除后，新 build 目录）

```text
$ cmake -S . -B /tmp/edgec-plat-11/exp-build -GNinja \
        -DCMAKE_BUILD_TYPE=Release -DENABLE_WEB_BUILD=OFF
-- Configuring done (5.8s)
configure_exit=0
$ grep -ci modbus /tmp/edgec-plat-11/exp-build/CMakeCache.txt
0
$ ninja -C /tmp/edgec-plat-11/exp-build open62541 edge_infra test_developer_manuals -j4
[493/493] Linking C executable tests/test_developer_manuals
build_exit=0
```

说明：该构建覆盖 DDS/IDL、libuv/cJSON/zlog/Paho/CURL/SQLite 链接路径与依赖 `edge-cli` 的手册测试可执行文件；`CMakeCache` 中无任何 modbus 残留。

SBOM 门禁：

```text
$ python3 ci/scripts/check_sbom.py --root .
✅ [SBOM_CHECK] 12 third-party component(s) have license entries.
sbom_rc=0
$ python3 ci/scripts/check_sbom_links.py --root . --linked-libs /tmp/edgec-plat-07/linked-libs.txt
✅ [SBOM_LINKS] 10 linked artifact(s) are declared in the SBOM manifests.
links_rc=0
```

## 5. 待办：端到端验收（等待 dcu SRP 批次释放 CPU）

按 verifier 要求，以下全量验收等通知后补入本节并追加提交：

1. 干净 Release 全产品构建（新目录，`-DENABLE_WEB_BUILD=OFF`）。
2. `-DEDGEC_PRODUCT=iems` 单产品构建。
3. 全量 ctest（至少含 `test_developer_manuals`、IDL 生成相关）。
4. 构建后 `git status --porcelain` 为空。
5. `check_sbom.py`、`run_guard_selftest.py` 复跑。

## 6. 残余与风险

1. `share/man` 删除后本前缀无 man 页面；不影响构建/测试。
2. libmodbus 组删除后，若未来接线需重新引入库/头/pkg-config 与 Find 模块。
3. J 组（`libzlog.a`、`libpaho-mqtt3c.a`、`*.la`，~1.6M）按计划 hold；`libuv.so` 因 CMake import check 必须保留。
4. 未执行全量构建/ctest；小构建只覆盖部分链接路径，最终以第 5 节为准。
5. 删除的文件均在 git 历史中，回滚 = `git revert` 本提交。
