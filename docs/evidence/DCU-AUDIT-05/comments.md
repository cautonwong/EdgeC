# 注释清单（DCU-AUDIT-05）

本单新增/修改注释：

- `cmd/dcu/dcu_inventory.h` `terminal_slot` 字段：说明 `UINT32_MAX` 未绑定、
  北向逻辑点号仍为 0、清空/删除后的接任规则（why：字段语义无法从类型看出）。
- `cmd/dcu/dcu_inventory.c` `_rebind_terminal`：说明绑定表离开后由最小 slot 表接任，
  以及 slot 回收后"最小 slot 近似最早"的边界（shortcut 的已知限制）。
- `cmd/dcu/dcu_inventory.c` `dcu_inventory_add_unit`：说明空档案第一只表绑定终端点、
  后续新增不移动绑定（why：保持正常新增的稳定性）。
- `cmd/dcu/dcu_inventory.c` `dcu_inventory_load_from_db`：旧注释"组合根可能只 memset
  了节点、没调用 init"在本单给节点补 `dcu_inventory_init` 后不再成立，改为
  "序号 0 保留给未分配：未初始化（memset）的容器也按 1 起号"；装载尾部新增
  "无条件重算绑定：memset 残留 0 与陈旧值都不能留"（why：空库必须解绑）。
- `cmd/dcu/dcu_node.c` `_node_ingest_sample` 头注释：由"槽位 0 是终端计量点约定"
  改为"绑定表（inventory.terminal_slot）进引擎，逻辑点号仍为 0"（行为变更同步同文件注释）。
- `tests/test_dcu_node_pipeline.c`：两个用例头注释说明期望值来自 DCU-AUDIT-05 spec；
  `test_sink_path_stats_and_soe` 夹具补加档案表的注释说明生产 sink 只轮询档案表。
- `tests/test_dcu_inventory.c` `test_inventory_load_rebinds_terminal`：说明 memset
  残留 0 与陈旧绑定都必须由装载重算（why：空库解绑不变量）。

删除的既有 why 注释：无。仅改写 `load_from_db` 的一处过时背景注释与
`_node_ingest_sample` 的契约注释（均因本单行为变化而必须同步）。

未新增 phase-narrating 注释；日志/断言字符串自解释。
