# DCU-D-56 证据总结

- 工单：D-56（`docs/plans/2026-11-30-dcu-audit-task-pool.md:133-143`）
- 分支：`dcu/D-56-tombstones`，基线 `feat/dcu` `34ec8e6b`
- 提交：`d3aa19f2`（删除五个墓碑 + 守卫）、`0f3605a6`（文档状态），证据文件在本次提交
- 结论：删除与守卫已完成并通过轻量门禁；重活轮（clean build + 告警门禁、ctest、acceptance）按 Coordinator 指示延后，标记为待验证，不按 VERIFIED 处理。

## 1. 变更

1. `git rm` 删除 `modules/edge_io/src` 下五个一行墓碑文件：`dcu_poller.c`、`dcu_dynamic_poller.c`、`dcu_inventory.c`、`dcu_router.c`、`dcu_storage.c`（共 5 行删除）。
2. 新增 `ci/scripts/check_no_edge_io_tombstones.py`：五个路径回归即失败；`modules/edge_io/src` 内再出现绝对 `/workspaces/` 路径也失败；`modules/edge_io/src` 目录缺失同样失败并提示更新守卫。
3. 正反夹具：`tests/guards/fixtures/good_edge_io_tombstones`、`bad_edge_io_tombstones`（五个路径）、`bad_edge_io_workspaces_path`（改名后的绝对路径文件）。
4. `run_guard_selftest.py` 登记：`TEST_MATRIX` 两条（`expect_bad` 分别为 `tombstone file is back` 与 `absolute /workspaces/ path`），live 列表新增 `check_no_edge_io_tombstones.py`。
5. 文档：`00-debt-register.md` 与 `04-southbound.md` 的 D-56 行标记已修复并改为守卫证据；`docs/plans/2026-08-01-ticket-roadmap.md` 两处旧路径改为 `cmd/dcu` 现路径。

## 2. 红/绿证据

| 证据 | 命令 | 结果 |
| --- | --- | --- |
| `red.log` | `check_no_edge_io_tombstones.py --root .`（删除前树） | rc=1，恰好五个 `tombstone file is back` |
| `guard-live.log` | 同上（删除后） | rc=0，`no DCU tombstones` |
| `guard-good.log` | `--root tests/guards/fixtures/good_edge_io_tombstones` | rc=0 |
| `guard-bad.log` | `--root` 两个坏夹具 | 均 rc=1；分别报五个路径与 `absolute /workspaces/ path` |
| `guard-selftest.log` | `run_guard_selftest.py` | rc=0（54s）；两条新矩阵条目 PASS，live `check_no_edge_io_tombstones.py` PASS，总输出 `PASSED successfully` |
| `doc-references.log` | `check_doc_references.py --root .` | rc=0 |
| `srp.log` | `check_single_responsibility.py --root .` | rc=0 |
| `configure.log` | `cmake -S . -B build-d56 -G Ninja -DCMAKE_BUILD_TYPE=Debug -DEDGEC_PRODUCT=dcu -DENABLE_WEB_BUILD=OFF` | configure rc=0；`build.ninja` 中 `modules/edge_io/src/dcu_` 无命中（rc=1），同名命中全部是 `cmd/dcu/...` 真实文件 |
| `residual-references.log` | `rg 'modules/edge_io/src/dcu_'`（排除 `docs/evidence`）、`rg '/workspaces/' modules/edge_io`、`git ls-files modules/edge_io \| rg dcu_` | 三项均无命中 |

## 3. 未跑项（重活轮）

CPU 与其他 agent 共享（load average 3.07-5.41，4 核），Coordinator 已预留重活轮。以下延后并保持待验证：

- clean build 与 `check_build_warnings.py`（需 clean-first 构建日志）
- focused 与全量 `ctest`
- acceptance

判断依据：五个文件从未出现在 `modules/edge_io/CMakeLists.txt` 的 `IO_SOURCES` 或两个 glob 中；`configure.log` 已证明生成图中不存在它们的路径。删除非编译文件不会改变编译单元集合，因此构建失败风险很低，但在重活轮跑出日志前不声称 VERIFIED。

## 4. 残余引用与残余风险

- 残留引用：源码、构建、脚本中为零。`docs/evidence/DCU-D-56/` 内的 `red.log`、`guard-bad.log` 与 `spec.md` 按设计引用被删路径，它们是红证据本身，已从残留 grep 中排除。
- 全仓仍有其它 `/workspaces/` 绝对路径（`CMakeLists.txt`、`go/`、`acceptance/`、生成的 IDL 注释等），属既有问题、不在 D-56 范围；守卫只负责 `modules/edge_io/src`。
- 守卫对 `modules/edge_io/src` 目录缺失会报错而非静默通过；若未来模块迁移，必须同步更新守卫。
- 构建/测试验收处于待验证状态，风险见第 3 节。
