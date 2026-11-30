# DCU-D-62 五栏规格：645 地址表随档案刷新

> 状态：spec 先行，实现与测试引用本文件。
> 来源：`docs/architecture/00-debt-register.md` D-62；`docs/architecture/09-architecture-refactor-proposal.md` 缺陷前置；
> 任务池 `/tmp/dcu-audit-tasks/docs/plans/2026-11-30-dcu-audit-task-pool.md` D-62。
> 现状：`cmd/dcu/dcu_driver_adapter.c:43-71` 的 `s_meter_addr_bcd[]` 按档案数组下标填充，
> 只在 `cmd/dcu/main.c:142` 启动时登记一次；`cmd/dcu/dcu_bus_source.c:161-166` 按
> `meter_idx` 提交，驱动在 `req_prepare` 用 `slave_id`（即该下标）取表地址
> （`adapters/io_drivers/src/driver_dlt645.c:274-280`）。档案增删后下标与地址脱节。

## 1. 业务规则（输入到输出的判断）

1. 645 表地址表是档案 `dcu_inventory_t` 的投影：第 i 项 = `meters[i].address` 的 6 字节
   BCD（A0 为最低字节，高 3 字节补 0），登记条数 = `inv->count`。投影只从档案重建，
   不做增量修补。
2. 6000 档案方法改变档案后，在同一调用返回前重建投影：
   新增 127/128、按配置序号改基本信息 129（含地址换主键）、改扩展信息 130、
   删除 131/132/133、清空 134。批量或落库失败触发的回滚（`_add_unit` 删除刚加的表、
   `dcu_inventory_restore_unit` 恢复快照）同样以最终档案状态重建，不留回滚前的投影。
3. 启动加载路径由组合根在首帧前重建一次（`dcu_inventory_load_from_db` 之后、
   `cmd/dcu/main.c:142`），启动后档案只经 6000 方法或该加载路径变化。
4. 总线源提交时仍用档案数组下标作为 `slave_id`；驱动按 `table[slave_id]` 取地址。
   本单不改这个索引语义，也不改 Modbus/698 的 `slave_id` 含义。
5. 档案清空后登记空表（count 0）；越界下标继续由总线源现存的 `idx-out-of-range`
   检查拒绝，不改提交前置条件。

## 2. 不变量（任何时刻必须成立）

1. 任一 6000 档案方法返回后，对每个 `i < inv->count`，
   `table[i] == bcd(inv->meters[i].address)`，且 `table_count == inv->count`。
2. 645 帧格式、控制码、DI 与 BCD 地址编码不变；只换表内容，不换表格式。
3. 地址只有一个真相源（档案）；表是派生投影，不引入第二份可写的地址真值。
4. 重建发生在档案变更的同一事件循环线程内；不新增加锁或跨线程状态。

## 3. 可观测输出

1. `edge_api_set_protocol_meta("DLT645", table, count)` 的入参：表内容与条数。
   这是 `cmd/dcu` 与 `edge_api` 的登记边界，驱动之后收到的就是这张表。
2. 由该表与提交下标经真实 `dlt645_driver.req_prepare` + `req_encode` 生成的请求帧：
   字节 1..6 为表地址，字节 0 为 0x68。
3. 档案本身可回读：删除后 `inv->count` 与 `meters[0].address`。

## 4. 验收判据

1. 用例：加入 A=`000000000001`、B=`000000000002` 两只表并做启动登记；用 6000 方法 131
   删除 A；以提交下标 0 生成 645 读请求帧。期望帧地址为 B 的 BCD
   `02 00 00 00 00 00`，登记条数为 1。
2. 同一个用例在父提交（无刷新）上必须红：帧地址仍是 A 的 `01 00 00 00 00 00`，
   或登记条数仍为 2。
3. 修复后同一用例必须绿；`test_dcu_698_archive` 既有用例保持绿。
4. 变异守卫 `DCU-D-62-addr-refresh`：中性化刷新调用后该用例红，恢复后绿。

## 5. 非目标

1. 不改 645 驱动、帧格式、地址 BCD 编码与 DI 映射。
2. 不改 Modbus/698 的 `slave_id` 含义；因此不采用"按稳定 slot 索引地址表"的方案
   （slot 会改变所有协议提交给驱动的从站号）。
3. 不解决"已提交但未编码的在途请求跨档案变更"的窗口（见 summary.md 残余风险）；
   本单保证表在档案变更完成后与档案一致。
4. 不新增公共 API、不加锁、不改档案容器结构。
5. 本地不跑 coverage 与 formal（由 main CI 覆盖）。
