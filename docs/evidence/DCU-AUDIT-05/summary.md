# DCU-AUDIT-05 证据包

终端计量点在档案清空与 slot 0 删除后仍然可用。

- 基线：`dcu/AUDIT-05-slot0` = `2753d7e8`
- 分支：`dcu/AUDIT-05-slot0`
- worktree：`/tmp/dcu-AUDIT-05`
- 红测试提交：`3ce3f37b`（只含 `tests/test_dcu_node_pipeline.c`）
- 修复提交：`e4c01539`（`cmd/dcu/dcu_inventory.{c,h}`、`cmd/dcu/dcu_node.c`、
  `tests/test_dcu_node_pipeline.c` 夹具、`docs/design/DCU_698_OBJECT_MODEL.md`、
  `ci/mutation_guards.tsv`）
- 证据：本提交
- 状态：未合并、未 push

## 缺陷与根因

`_node_ingest_sample` 用 `device_id == 0` 判断终端计量点，而 `0` 只是"第一只加入档案的表的 slot"。`dcu_inventory_clear`（6000 M134）保留 `next_slot`，`_alloc_slot` 单调递增，所以清空后重新加表再没有任何表拿到 slot 0；6000 M131 删除 slot 0 的表同样。此后统计、需量、停上电与 3011/3106 全部冻结，只有进程重启才恢复。

## 决策：终端计量点契约

逻辑点号固定 0（北向契约不变）；数据来源是 `dcu_inventory_t.terminal_slot`：
空档案第一只加入的表绑定，正常新增不移动，绑定表删除后由仍存活的最小 slot 表接任，清空解绑，装载后未绑定时绑定最小 slot。`next_slot` 不重置、slot 不复用、`MAX_METERS` 不变、无动态内存、无新增全局状态。档案变更不复位统计/需量/SOE/3011 历史（终端点累积量随终端点保留）。

## 红证据

```
cmake --build build -j4 --target test_dcu_node_pipeline
ctest --test-dir build -R '^test_dcu_node_pipeline$' --output-on-failure
```

旧实现 + 新用例（`3ce3f37b`）结果（`red.log`）：

```
[  ERROR   ] --- 2 != 17
[   LINE   ] --- /tmp/dcu-AUDIT-05/tests/test_dcu_node_pipeline.c:470: error: Failure!
[  FAILED  ] test_terminal_point_survives_archive_clear
[  ERROR   ] --- 0 != 15
[   LINE   ] --- /tmp/dcu-AUDIT-05/tests/test_dcu_node_pipeline.c:548: error: Failure!
[  FAILED  ] test_terminal_point_moves_when_bound_meter_deleted
[  PASSED  ] 5 test(s).
```

## 绿证据

修复提交 `e4c01539` 上：

```
ctest --test-dir build -R 'dcu|dlt698' --output-on-failure
100% tests passed, 0 tests failed out of 56
```

`runtime.log`：`test_terminal_point_survives_archive_clear` 与 `test_terminal_point_moves_when_bound_meter_deleted` 均 `[ OK ]`。

## 变异守卫

`ci/mutation_guards.tsv` 新增 `DCU-AUDIT-05-terminal-slot-bind`，把绑定判断变异回 `device_id != 0`。`mutation.log`：mutated test rc=8，restored bytes/hash 校验通过，restored test rc=0。本单未新增 guard 脚本，`run_guard_selftest.py` 无需新增矩阵项。

## 守卫 / 资源

`check_no_dynamic_memory.py`、`check_protocol_id_isolation.py`、`check_doc_references.py` 绿；Clean Release 构建 0 warning。

## 改动文件

- `cmd/dcu/dcu_inventory.h`：新增 `terminal_slot`
- `cmd/dcu/dcu_inventory.c`：init/clear 解绑、add 绑定、remove 改绑、load 绑定
- `cmd/dcu/dcu_node.c`：创建时 `dcu_inventory_init`；采样缝按 `terminal_slot` 放行
- `tests/test_dcu_node_pipeline.c`：两个档案变更回归用例与 sink 夹具补表
- `docs/design/DCU_698_OBJECT_MODEL.md`：Class 2 / Class 14 行同步绑定语义
- `ci/mutation_guards.tsv`：`DCU-AUDIT-05-terminal-slot-bind`
- `docs/evidence/DCU-AUDIT-05/`：证据包

`diffstat.txt` 由 `git diff --stat 2753d7e8..e4c01539` 生成，不列证据文件自身。

## 未决 / 说明

- 未合并、未 push；验收与 ASAN 由 verifier 串行执行。
- slot 用尽回收后按最小 slot 近似最早表，沿用既有回收规则。
- 若产品要求绑定变化时清零终端点历史，需要新契约，不在本单。
