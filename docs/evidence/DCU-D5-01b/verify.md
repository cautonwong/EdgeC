# DCU-D5-01b 独立验证报告

## 1. 独立预期推导
- **标准与规格依据**：DL/T 698.45 Class 2 最大需量（`0x1010..0x1013` / `0x1020..0x1040`）与 `docs/evidence/DCU-D5-01b/spec.md`。
- **独立期望值**：
  - 未注入样本时最大需量为 `0`，发生时间为 `NULL`。
  - 15 分钟滑差环形窗口需填满 15 个连续 1 分钟子周期后才更新最大需量；连续注入 15 个功率样本（如 `10.0 kW`）后，滑差平均应为 `10.0 kW`（`0.0001 kW` 单位编码为 `100000`），总及对应费率均更新；复位后清零。

## 2. 合并树实测结果（`feat/dcu`）
- **Clean Release Build + Warnings**：`check_build_warnings.py` 0 warning。
- **目标回归**：`test_dcu_698_demand` 9/9 passed，`ctest -R 'dcu|dlt698'` 全绿。
- **守卫自检**：`run_guard_selftest.py`（含 `check_no_dynamic_memory.py`、`check_stack_usage.py`、`check_open_closed_plugins.py`）全绿。
- **ASAN**：`test_dcu_698_demand` 0 泄漏/越界。
- **结论**：`VERIFIED`。
