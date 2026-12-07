# DCU-D-56 五栏规格：删除 edge_io 五个一行墓碑文件

基线：`feat/dcu` `34ec8e6b`；分支 `dcu/D-56-tombstones`。
任务：`docs/plans/2026-11-30-dcu-audit-task-pool.md:133-143`（D-56）。
来源：`docs/architecture/00-debt-register.md:121`、
`docs/architecture/09-architecture-refactor-proposal.md:148-163`（阶段 1）、
`docs/architecture/04-southbound.md:145`。

## 1. 五栏

| 业务规则 | 不变量 | 可观测输出 | 验收判据 | 非目标 |
| --- | --- | --- | --- | --- |
| S1 五个墓碑文件删除，不替换成转发头、空文件或 `.gitkeep`。它们是 `/workspaces/...` 一行注释，不是模块。 | 删除后 `modules/edge_io/src` 下不存在 `dcu_poller.c`、`dcu_dynamic_poller.c`、`dcu_inventory.c`、`dcu_router.c`、`dcu_storage.c` 任一路径；`git ls-files` 也不再列出。 | `git ls-files modules/edge_io/src`；`test ! -e <path>`。 | 五个路径均不存在，且 `git status` 无残留。 | 不移动 `cmd/dcu` 下同名的真实源文件；不改其内容。 |
| S2 构建面不变：五个文件从未在 `modules/edge_io/CMakeLists.txt` 的显式 `IO_SOURCES` 列表中，也不在 `src/engines/*.c`、`src/requests/*.c` 两个 glob 内，删除不改变 `edge_io` 目标的源集合。 | 删除前后 `edge_io` 编译单元集合相同。 | CMake 源列表文本；配置与构建日志。 | 重活轮：clean configure + build 通过，无新增告警。 | 不改 `modules/edge_io` 的 CMake 结构、模块边界或目录布局。 |
| S3 源码与构建引用零残留：没有任何 include、CMake、脚本把 `modules/edge_io/src` 的五个路径当作输入。测试里的 `dcu_*` 包含解析到 `cmd/dcu` 同名头文件。 | `rg` 在源码与构建文件中不再命中 `modules/edge_io/src/dcu_{poller,dynamic_poller,inventory,router,storage}\.c`；`modules/edge_io` 下无 `dcu_*.h`。 | `rg` 输出为空；`git ls-files modules/edge_io` 无 `dcu_`。 | grep 无任何命中；`check_doc_references.py` rc=0。 | 只把历史路线图两处文件清单里的旧路径改为现路径，不改其计划内容与状态。 |
| S4 守卫防回归：新增 `ci/scripts/check_no_edge_io_tombstones.py`，五个路径回归即失败；`modules/edge_io/src` 内再出现绝对 `/workspaces/` 路径也失败。 | 守卫对删除前的树报五个文件（红）；删除后 rc=0；坏夹具 rc=1 且输出含 `EDGE_IO_TOMBSTONE`；守卫登记在 `run_guard_selftest.py` 的 `TEST_MATRIX` 与 live 列表。 | 守卫 stdout 的 `✅`/`❌ [EDGE_IO_TOMBSTONE]` 与退出码；`run_guard_selftest.py` 的 PASS/FAIL 行。 | `red.log` 记录删除前 rc=1 与五条命中；删除后 guard live rc=0、good 夹具 rc=0、bad 夹具 rc=1；`run_guard_selftest.py` rc=0。 | 不把守卫扩成全仓绝对路径扫描；不新增豁免基线。 |
| S5 文档状态同步：`00-debt-register.md` 与 `04-southbound.md` 的 D-56 行标记已修复，不再把已删除路径写成现存的证据。 | 两个文档扫描目标中不再存在指向已删文件的 `path:line` 引用行；`check_doc_references.py` rc=0。 | `python3 ci/scripts/check_doc_references.py --root .` 的退出码与 `[DOC_REFERENCES]` 行。 | doc 守卫 rc=0；D-56 行含 evidence 路径与守卫名。 | 不改 09 阶段计划的状态与 2026-08-01 历史路线图。 |
| S6 行为不变：没有生产代码、测试或配置引用被删文件，删除不改变任何产品行为。 | 定向测试与全量 ctest 结果与删除前一致。 | ctest focused/full 日志。 | 重活轮：focused 与全量 ctest 通过。 | 不改测试期望；不改 `cmd/dcu` 实现。 |

## 2. 现状证据（基线 34ec8e6b，改动前）

1. 五个文件各 1 行，内容相同：`// 💡 [ARCH] 本文件已物理移动至 /workspaces/edgeos/EdgeC/cmd/dcu/ 目录下，实现集中器自治解耦！`
   `wc -l` 均为 1。
2. `modules/edge_io/CMakeLists.txt:6-16` 的 `IO_SOURCES` 显式列出 8 个文件；
   `:3-4` 只 glob `src/engines/*.c` 与 `src/requests/*.c`。五个墓碑不在其中，也没有被任何
   `add_library`/`add_executable` 引用。
3. `rg` 在构建、源码、脚本中找不到 `modules/edge_io/src/dcu_*.c` 的引用；命中只出现在
   架构文档（00、04、09）与 2026-08-01 历史路线图。
4. `git ls-files modules/edge_io` 无 `dcu_*.h`；测试包含的 `dcu_poller.h`、`dcu_router.h`、
   `dcu_storage.h`、`dcu_inventory.h` 由 `cmd/dcu` 提供。
5. `docs/architecture/00-debt-register.md:121` 与 `docs/architecture/04-southbound.md:145`
   把五个路径列为现存证据；删除后 `check_doc_references.py` 会把它们报为“文件不存在”，
   因此必须在同一次改动里更新这两行。

## 3. 验收命令

```bash
python3 ci/scripts/check_no_edge_io_tombstones.py --root .                     # rc=0
python3 ci/scripts/check_no_edge_io_tombstones.py --root tests/guards/fixtures/good_edge_io_tombstones  # rc=0
python3 ci/scripts/check_no_edge_io_tombstones.py --root tests/guards/fixtures/bad_edge_io_tombstones   # rc=1, EDGE_IO_TOMBSTONE
python3 ci/scripts/run_guard_selftest.py                                       # rc=0
python3 ci/scripts/check_doc_references.py --root .                            # rc=0
```

重活轮（Coordinator 释放后）：clean configure + build（`check_build_warnings.py` 口径）、
`check_single_responsibility.py`、focused 与全量 ctest、acceptance。
