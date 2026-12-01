# DCU-AUDIT-27 证据包总结（Summary）

- 工单：DCU-AUDIT-27
- 标题：6013 任务单元空时标按表49 编码无效值
- 状态：Done（focused 验证通过；全量留 6h 窗口）
- 日期：2026-12-01
- 分支：`dcu/AUDIT-27-empty-time`，基于 main `dac261ca`（分支 merge `a0c938dd`）

## 结论

1. 无排程的开始/结束时间由 `1C 00 00 00 00 00 00 00` 改为表49 无效值 `1C FF FF FF FF FF FF FF`。
2. `_put_empty_time` 改为调用共享 helper `dcu_698_put_invalid_date_time_s`，无效时标编码只有一处实现。
3. 6012 Add 入站“全 0 = 无窗口”策略不变；测试 helper 用 `stamp` 参数区分入站与出站编码。
4. mutation `DCU-AUDIT-27-empty-time` 红 rc=8、恢复绿 rc=0。

## 提交

| 提交 | 内容 |
| --- | --- |
| `022039dc` | 红测试 + `red.log` |
| `95ce527c` | 修复 + configure/green/focused 日志 |
| `70979288` | mutation 行 + ASAN/守卫日志 + summary/verify |
| 补交提交（分支 tip） | `mutation.log`，关闭 auditor finding `DCU-AUDIT-27-evidence` |

## 原始结果

见 `verify.md` 的命令与 rc 表。

## 改动文件

- `cmd/dcu/dcu_698_axdr.c`：`_put_empty_time` 改调 `dcu_698_put_invalid_date_time_s`。
- `tests/test_dcu_698_tasks.c`：`_unit` 增加 `stamp` 参数；`_encode_expected_unit` 用 `0xFF`；新增 `test_a2_empty_time_is_table49_invalid`。
- `ci/mutation_guards.tsv`：新增 `DCU-AUDIT-27-empty-time`。
- `docs/evidence/DCU-AUDIT-27/`：spec、verify、summary 与原始日志。

## 残余风险 / 未做

1. mutation runner 收尾 catch-up build rc=124（负载），行本身已红/绿；全量窗口复跑。
2. 全量 ctest、全量构建、Web 构建未跑（按调度只跑 focused）。
3. 6012 入站窗口策略未改（非目标）。
