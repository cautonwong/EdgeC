# DCU-D-62 summary：645 地址表随档案刷新

- 分支：`dcu/D-62-addrtable`
- worktree：`/tmp/dcu-D62-addr`
- 基线：`1151765a`（feat/dcu）
- 红测试：`c2309bc4`；修复：`1b5ca8a3`；spec：`8a9885c3`；证据：本提交
- 规格：`docs/evidence/DCU-D-62/spec.md`

## 缺陷与根因

`dcu_driver_adapter_set_meters` 只在 `cmd/dcu/main.c:142` 启动时调用一次，把档案按下标
写成 645 表地址表并登记到 `edge_api`。6000 档案增删会改变 `inv->meters` 的顺序与条数
（删除用末元素覆盖删除位），但表不重建；`dcu_bus_source` 仍按数组下标提交，驱动在
`req_prepare` 用同一 `slave_id` 取表地址，于是档案变更后的请求可能发给错误的电表。

## 修法

在 6000 档案应用服务 `dcu_698_acq_6000_execute` 的单一出口重建投影：
`dcu_driver_adapter_set_meters(inv->meters, inv->count)`。方法 127/128（新增，含批量
失败回滚）、129/130（更新，含落库失败恢复快照）、131/132/133（删除）、134（清空）
都在同一调用内完成重建。启动加载路径保持组合根原有的一次登记。表仍是档案的投影，
645 帧格式、DI/BCD 编码和 Modbus/698 的 `slave_id` 语义均未改变。

## 证据

| 项 | 命令 | 结果 | 文件 |
| --- | --- | --- | --- |
| 红（父提交） | `CMOCKA_TEST_FILTER=test_645_addr_table_follows_archive_delete ./build/tests/test_dcu_698_archive` | rc=1，帧地址 `01 00..` ≠ 期望 `02 00..` | `red.log` |
| focused 绿 | 同一用例 | rc=0 | `focused.log` |
| 相关套件 | `ctest -R '^(test_dcu_698_archive\|test_driver_dlt645\|test_dlt645_control\|test_driver_registry_dcu\|test_dcu_poller\|test_dcu_inventory)$'` | 6/6 passed | `focused.log` |
| 全量 | `ctest --test-dir build -j4 -E '^app_platform_e2e$'` | 441/441 passed，119.06s（含 guard 反驳自测 60.50s） | `tests.log` |
| ASAN | `build-asan` 的变更用例 | ctest 4/4 passed；直跑 `test_dcu_698_archive` 10/10，`detect_leaks=1`，无 sanitizer 报告 | `asan.log` |
| 验收 | `TESTPLATFORM=/home/edge/test-platform ./acceptance/run.sh dcu` | 2/2 验收任务退出码 0（3 + 35 用例） | `runtime.log` |
| 变异守卫 | `run_mutation_guards.py --only DCU-D-62-addr-refresh` | mutated rc=8 红，restored rc=0 绿 | `mutation.log` |
| 编译告警 | `check_build_warnings.py`（clean build 日志） | 0 new violations | `build-warnings.log` |
| SRP | `check_single_responsibility.py` | rc=0 | `srp.log` |
| 架构静态 | plane/component/composition/protocol-id/catalog/guard-path | 全部 rc=0 | `check_*.log` |
| 静态分析 | `run_fanalyzer.py --build-dir build --jobs 4` | 5 known findings，no new reports | `fanalyzer.log` |
| 文档引用 | `check_doc_references.py` | rc=0 | `doc-references.log` |

## 决策与未解分叉

- 选“档案变更后重建”而不是“按稳定 slot 索引表”：`dcu_bus_source` 对 645/698/Modbus
  共用同一个 `slave_id`，Modbus 驱动把它当线上从站号（`>247` 拒绝），改成 slot 会改变
  其它协议的寻址语义，超出 D-62 范围。见 spec 非目标 2。
- 刷新点只有一个（6000 方法出口），不逐方法补调用；批量与回滚路径由出口统一覆盖。

## 残余风险

1. 已提交但尚未编码的在途请求跨档案变更时，仍可能按旧下标取到重建后的表；本单只保证
   档案方法返回后表与档案一致。窗口与总线队列深度相关，验收未覆盖。
2. 表尾超出 `count` 的旧项保留在静态数组里，但 `count` 限制驱动索引，不会被读到。
3. 验收套件不执行 6000 档案增删，`runtime.log` 证明真实二进制无回归，不证明本缺陷在
   北向线路上端到端修复；端到端证据是 `test_dcu_698_archive` 的真实 6000 应用服务 +
   真实 645 驱动编码。
