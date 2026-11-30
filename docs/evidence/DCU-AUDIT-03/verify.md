# DCU-AUDIT-03 自验：Class 23 总加组标准一致性

- 分支：`dcu/AUDIT-03-class23`
- worktree：`/tmp/dcu-AUDIT-03`
- 基线：`3e336ade`（spec `42db973c` 合入最新 `feat/dcu` `e042864d`，含 AUDIT-01/05/02）
- 红测试：`94dd84b6`；修复：`6a596946`；证据：本提交
- 状态：focused、ASAN/UBSAN、静态门禁与变异守卫自验完成；全量 441、acceptance 与 coverage 留给 verifier 复核

## 1. 独立预期推导

依据 `docs/698_parsed.md` 7.3.23 表190/191/192，不读实现：

- A2 总加配置表 = array 总加组配置单元；单元 = structure(3){TSA, 总加标志 enum{正向(0),反向(1)}, 运算符 enum{加(0),减(1)}}。A-XDR 顺序固定为 TSA、总加标志、运算符；TSA 标签 0x55，长度 2..17。
- M1 清空，参数 NULL（`00`）；M3 添加一个，参数一个单元；M4 批量添加，参数 `01 NN` + NN 个单元；M5 删除一个，参数 TSA `55 LL <TSA>`；M2 执行是可选、instance-specific，本产品无语义。
- A7..A10 是日/月有功/无功电量 `array 电能量`（long64，首元素总额，其后费率 1..n）。本单没有 producer，按拍板回 DAR 5；A3..A10 同为 DAR 5。
- 验收帧（Data 字段）：
  - U1 = `02 03 55 06 05 00 00 00 00 01 16 00 16 00`（正向，加）
  - U2 = `02 03 55 06 05 00 00 00 00 02 16 01 16 01`（反向，减）
  - U3 = `02 03 55 06 05 00 00 00 00 03 16 00 16 00`
  - A2 空 = `01 00`；A2 一个 U1 = `01 01` + U1；M4 = `01 02` + U2 + U3；M5 删 U2 = `55 06 05 00 00 00 00 02`
- DAR 合同：M1/M3/M4/M5 成功 0；M2 5；畸形 7；容量满 2（偏差 D-AUDIT-03-1）；M5 未配置 TSA 6；A3..A10 5。

## 2. 观测

| 命令 | 原始结果 |
| --- | --- |
| 红提交上 focused（`red.log`） | `test_dcu_698_axdr` `-24 != -21`；`test_dcu_698_p4_matrix` `2 != 5`、`5 != 0`；`test_dcu_698_object_model` mask 断言红；`test_dcu_698_group` 旧域测试仍绿 |
| clean Release build（925 目标） | rc=0；`check_build_warnings.py` 0 新告警 |
| `test_dcu_698_group` | 6/6 passed |
| `test_dcu_698_object_model` | 28/28 passed |
| `test_dcu_698_axdr` | 64/64 passed |
| `test_dcu_698_p4_matrix` | 13/13 passed |
| `test_driver_dlt698` | 34/34 passed |
| `ctest --test-dir build -R 'dcu\|dlt698'` | 56/56 passed，29.36s |
| 变异 `DCU-AUDIT-03-class23-dar5` | mutated rc=8（红），restored rc=0（绿） |
| 变异 `DCU-AUDIT-03-class23-m4-batch` | mutated rc=8（红），restored rc=0（绿） |
| 变异 `DCU-D4-09-group-attr16-advertised` | mutated rc=8（红），restored rc=0（绿），ACL 仍为 18 |
| ASAN+UBSAN 5 目标（`detect_leaks=1`，`halt_on_error=1`） | 6/64/13/28/34 全 passed，无 sanitizer 报告 |
| 静态门禁 | SRP、doc references、stack、no dynamic memory、public structs、component boundary、protocol ID isolation、alloc null、resource discipline、caller-allocated storage、composition root、plane isolation、guard path independence、protocol selection、IEMS control slave、build freshness 全 rc=0 |

原始输出见同目录 `red.log` 与 `tests.log`。

## 3. 契约评审

- D1：ACL 保持 A1..A18 只读、M1..M5 只读；`attr_mask` A2..A10；GET A3..A10 产品源无条件 DAR 5。
- D2：A7..A10 只锁 `array 电能量`（long64）形状与 A18 换算，不定义费率个数、不接 producer。
- D3：`calc_flag` 已从线和域模型删除；`total_flag`（0 正/1 反）与 `operator_flag`（0 加/1 减）替代；无参与标志。
- D4：组满 DAR 2；偏差 `D-AUDIT-03-1` 记录在 `spec.md` 与 `DCU_698_DEVIATIONS.md`。
- D5：`dcu_698_group_sample` 保留为内部/测试域引擎；对象读路径不引用 `has_sample`，不接任何线上路径。
- `cmd/dcu/dcu_698_axdr.c` 由 1419 行降到 1354 行；Class 23 解码移到 `cmd/dcu/dcu_698_group_axdr.c`（104 行），公开原型仍在 `dcu_698_axdr.h`。

## 4. 结论

**VERIFIED（focused + 门禁）**。红先测试在修复前红、修复后绿；A2 往返、M1/M3/M4/M5、A3..A10 DAR 5、容量/畸形/缺失 TSA 的 DAR 合同由 wire 级和源级测试覆盖；两条新变异守卫与既有 ACL 守卫均红/绿敏感；ASAN/UBSAN 与静态门禁全绿。

全量 `ctest -E '^app_platform_e2e$'` 441/441、acceptance 3 连、`check_coverage.py` 与 formal 未在本机跑，留给 verifier 按 CPU 情况复核。

## 5. 残余风险

- 组满回 DAR 2 而不是标准 DAR 8「越界」，已在 `D-AUDIT-03-1` 登记，需在扩展 `edge_slave_plane.h` rc 映射时复核。
- `dcu_698_group_sample` 仍是内部/测试引擎，没有生产调用者；接入 producer 前 A3..A10 始终 DAR 5。
- M4 数组计数上限 16（产品容量），17 个单元即使含重复 TSA 也回 DAR 2，是产品限制而非标准语义。
- coverage 与全量 441/acceptance 未在本机复跑。
