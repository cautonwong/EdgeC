# DCU-P3-9-HEARTBEAT-DEMO-SLOT：演示遥控按地址解析稳定 slot

分支 `dcu/P3-9-heartbeat-demo-slot`，工作树 `/tmp/edgec-land/p3-9-heartbeat-demo-slot`，
基线 `99318550`（= `feat/dcu` = `main`）。**未合并、未 push。**

## 问题与根因

`dcu_heartbeat_control_tick` 在 demo 模式下把 `0` 写死传给
`dcu_698_control_legacy_action`，而它自己的日志行声明目标是 `Meter 10000001`：

- slot 0 属于档案里排序最前的另一只表（测试里是 `000000000001`），演示遥控
  实际拉的是那只表的闸；
- 删除 slot 0 的表后 `dcu_inventory_by_slot(slot 0)` 返回 NULL，legacy action
  以 `EDGE_SLAVE_SRC_NOT_FOUND` 拒绝，演示遥控一次也不出门。

`slot_id` 是表在影子表/存储里的稳定身份（`dcu_inventory_remove` 换位删除后
下标会变、slot 不变），演示表必须按通信地址 `"10000001"` 从档案解析后取
`production_meter_t.slot_id`，而不是按下标或常量 0。

## 改动

- `cmd/dcu/dcu_heartbeat.c`：`dcu_heartbeat_control_tick` 经
  `dcu_node_get_inventory(hb->node)` + `dcu_inventory_get(inv, "10000001")`
  取演示表；找不到时 `LOG_WARN` 后跳过，绝不回落 slot 0；找到时调用
  `dcu_698_control_legacy_action(meter->slot_id, 1)`。
- 生产路径（非 demo）一行未改：`dcu_heartbeat_tick` 与生产分支的
  刷盘/日志行为保持原样。

## 测试（先红后绿）

红（commit `568fbbe1`，只含测试；原始输出见 `red.log`）：同一命令
`ctest --test-dir build -R '^test_dcu_runtime_health$' --output-on-failure`
2 个新用例失败、4 个旧用例通过：

- `test_demo_control_targets_demo_meter_slot`：control sink 实际收到
  `"000000000001"`，期望 `"10000001"`，证明旧码命中 slot 0；
- `test_demo_control_skips_missing_demo_meter`：档案无 `10000001` 时 sink
  仍被调用 1 次，期望 0 次，证明旧码不跳过。

用例用 `dcu_router_set_control_sink` 注入记录型 sink，观察
`dcu_698_control_legacy_action` 经 `dcu_698_internal_control_sink` 拿到的
实际目标地址/OI/动作；档案里 `000000000001`、`000000000002` 先于
`10000001` 加载，演示表稳定 slot 为 2，与 slot 0 分叉。

绿（commit `67f1f929`）：

- `ctest --test-dir build -R '^test_dcu_runtime_health$' -V`：
  6/6 子用例通过（含原有 `test_demo_freeze_trigger_uses_slot_identity`、
  `test_demo_mode_restores_bench_behavior`），1/1 ctest 通过；
- `ctest --test-dir build -R 'dcu|dlt698' --output-on-failure`：
  45/45 通过，0 失败（79.78s）。

原始输出见 `tests.log`。

## 证据文件

- `red.log`：修复前定向用例失败原文；
- `tests.log`：修复后定向（-V，6 子用例）与 dcu/dlt698 子集（45 用例）原始输出；
- `diffstat.txt`：`git diff --stat 99318550..HEAD`；
- `comments.md`：本任务无新增代码注释。

## 未决

- 建议为 control tick 登记 `ci/mutation_guards.tsv` 条目（本任务只允许改
  `cmd/dcu/dcu_heartbeat.c` 与 `tests/test_dcu_runtime_health.c`，未改守卫清单）：
  变异 `dcu_698_control_legacy_action(meter->slot_id, 1)` →
  `dcu_698_control_legacy_action(0, 1)`，用
  `CMOCKA_TEST_FILTER=test_demo_control_targets_demo_meter_slot` 定向跑
  `test_dcu_runtime_health`，必须变红。现有 `DCU-F5-heartbeat-slot`
  只变异冻结路径 `trigger.device_id`，不覆盖本路径。
- `dcu_698_control_legacy_action` 仍按 698 对象模型的全局档案解析 slot；
  本次按任务要求从 `hb->node` 档案解析地址，单节点装配下两者一致，
  多节点场景不在本单范围。
