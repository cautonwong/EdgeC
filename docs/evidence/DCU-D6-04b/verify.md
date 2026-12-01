# DCU-D6-04b 独立验证报告

## 1. 独立预期推导

- **依据**：`docs/evidence/DCU-D6-04b/spec.md`、`docs/698_parsed.md` 表 3301 与 3011 条目、表 49 非法时标。
- 3011 A2 是 `array` 标准事件记录单元：`structure(5){double-long-unsigned 序号, date_time_s 发生, date_time_s 结束（未结束编 0x1C+7×FF）, NULL 发生源, array(0) 上报状态}`。
- 独立时间核对：`TZ=Asia/Shanghai date -d @1704135845` = 2024-01-02 03:04:05；`@1704143167` = 2024-01-02 05:06:07 → 发生/结束字节应为 `1C 07E8 01 02 03 04 05` 与 `1C 07E8 01 02 05 06 07`。
- 空表 `01 00`；一条发生记录 28 字节（表头 2 + 单元 26）；恢复后只改结束时间字段。
- DAR：A3/A9 → 5（类定义未实现）；A11 驱动层先被 ACL 拒为 3，resolver 层 4。

## 2. 分支实测（`dcu/D6-04b-batch12`，`c116f29e`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`。
- `ctest -R test_dcu_698_p4_matrix` → 通过；ASAN 11/11 通过。
- 用例固定 `TZ=CST-8` 并在 teardown 恢复，其余 10 个用例不受影响。

## 3. 合并树实测（`feat/dcu`，`3d4da55a`）

- Clean Release 0 告警；`ctest -R 'dcu|dlt698'` 56/56 通过。
- **结论**：`VERIFIED`。

## 4. 旁注

- 基线在 ASAN 编译选项下会报 `cmd/dcu/dcu_698_class_acq.c:404 strncpy` 可能截断（Release 干净日志无此告警，非本批引入）。
