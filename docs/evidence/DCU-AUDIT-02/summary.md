# DCU-AUDIT-02 证据包

Class 18 F001 按 DL/T 698.45 修正，缺源回 DAR 5；M9 块数据经 option B `action_result` 端口回传。

- 分支：`dcu/AUDIT-02-class18`
- worktree：`/tmp/dcu-AUDIT-02`
- 基线：`9127375d`，已 merge 最新 `feat/dcu`（含 main `e27c6798`）到 `be6c2203`
- 拍板：AUDIT-26，跟标准修，缺源回 DAR 5
- spec：`7eee091c`；红测试：`072ff1d3`；修复：`43ef0cdb`；证据：`1a2ead4f`；
  拆分：`7f73a2d2`；预算/文档：`1e96e3ce`（当前 tip）
- 状态：未合并、未 push；全量 ctest 441/441、acceptance 3 连、全量 mutation 43/43、formal strict 全绿

## 缺陷与根因

F001 把 bitmap 编在 A3，A4 不可读；M7 要求 structure(4) 平铺字段，标准是 structure(3) 嵌套文件信息；M9 取裸 long-unsigned，标准是 structure(1){块序号}，且 ACTION 路径丢弃块数据；M10 被改成 CRC 校验，标准是软件比对 structure(5)。现有测试锁定的是非标行为。

## 契约变更（option B）

`foundation/include/edge_slave_plane.h` 新增可选 `action_result(ctx, omd, buf, cap, len)` 和 `EDGE_SLAVE_ACTION_RESULT_MAX 512`。驱动在 `accept_action` 返回 0 后调用一次，填写 ACTION-Response 的 Data；取不出数据按失败 DAR 回。`accept_action` 签名和 106 个调用点不变。`contracts/schema/core_readonly_whitelist.txt` 已加 AUDIT-02 登记注释，架构签字随合入申请。

## 模块拆分（SRP）

`cmd/dcu/dcu_698_axdr.c` 达到 1617 行，触发 SRP 1500 行门禁。F001 的 M7/M8/M9/M10 解码、
BIT STRING/字节串辅助、`read_file`/`action_file` 与 M9 应答暂存移到
`cmd/dcu/dcu_698_file_axdr.c`；公开原型仍在 `cmd/dcu/dcu_698_axdr.h`，对象模型与北向适配器调用点不变，
`dcu_698_axdr.c` 现 1419 行。`dcu_698_axdr_action_result` 直接注册进北向 ops，
`cmd/dcu/dcu_north_adapter.c` 保持 203 行（基线 205）。组合根预算与 doc-reference 门禁均绿。

## 标准结构

- A3 命令结果 enum，`16 <1 byte>`；0..99 进度、100 成功、104..112 失败、255 复位默认。
- A4 传输块状态字 bit-string，`04 <bit count> <bytes>`，bitN=1 表示第 N 块成功；线上 MSB-first，内部 LSB-first 位图编码时翻转。
- M7 `structure(3){文件信息 structure(6){源文件, 目标文件, 文件大小, 文件属性 bit-string(3), 文件版本, 文件类别}, 传输块大小, 校验 structure(2){校验类型, 校验值}}`。
- M8 `structure(2){块序号, 块数据}`。
- M9 参数 `structure(1){块序号}`，应答 `structure(1){块数据 octet-string}`。
- M10 `structure(5){CPU 编号, 密钥索引, 因子起始地址, 数据起始地址, 待加密数据长度}`；无 ESAM/软件镜像来源，合法帧回 DAR 5，形状错回 DAR 7。

## 红证据

`red.log`：`test_dcu_698_p4_matrix` 编译红（没有 `action_result` 成员）；`test_dcu_698_file` `-20 != -21`、`3 != 2`；`test_dcu_698_axdr` `-21 != 0`、`-22 != 0`；`test_dcu_698_object_model` 掩码 `0c` vs `1c`；`test_driver_dlt698` `0 != 1`。

## 绿证据

- focused 6/6：`test_dlt698_axdr`、`test_dcu_698_file`、`test_dcu_698_object_model`、`test_dcu_698_axdr`、`test_driver_dlt698`、`test_dcu_698_p4_matrix`。
- 驱动/线级 3/3：`test_dlt698_action`、`test_dcu_698_wire_vectors`、`test_dlt698_conformance_suite`。
- ASAN 同 6 目标，`detect_leaks=1`，6/6。
- 变异守卫 `DCU-AUDIT-02-f001-a3-enum` 红 rc=8 / 绿 rc=0。
- Release clean build 0 error、0 warning；build warning、protocol ID isolation、plane isolation、stack、doc references、component boundary、alloc null、zero dynamic memory、resource discipline、public structs、caller-allocated storage、SRP、composition-root budget 全 rc=0。
- 全量 `ctest --test-dir build -j4 -E '^app_platform_e2e$'` 441/441 绿。
- acceptance 3 连、全量 mutation 43/43、formal strict 全绿。

## 残余

- `action_result` 是紧随 `accept_action` 的两次调用耦合，端口头已写明。
- F001 内存会话是进程单例，沿用既有行为。
- 文件名保留 63 字节产品上限。
- M4 校验、持久文件存储、DFU 激活/回滚、ESAM/软件镜像仍是非目标，回 DAR 5。
- acceptance 与 formal 已在最终树跑绿。
