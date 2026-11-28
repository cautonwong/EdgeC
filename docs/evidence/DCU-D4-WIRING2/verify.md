# DCU-D4-WIRING2 独立验证报告

## 1. 独立预期推导
- **标准与规格依据**：DL/T 698.45 Class 18（`0xF001`）与 Class 25/26（`0x4500..0x4501`, `0x4510..0x4517`）、`docs/evidence/DCU-D4-WIRING2/spec.md`。
- **独立期望值**：
  - `0xF001` 经 `dcu_north_accept_action` 执行 M7（启动）+ M8（写块）+ M10（CRC32 校验）应返回 `0`；M2/DFU 激活无硬件端口仍诚实回 DAR 5；`A2`/`A3` 经 `dcu_north_resolve_axdr` 返回合法 A-XDR。
  - `0x4500`/`0x4510` 接入 `dcu_698_comm` 配置读写，且 `0x4510 A5` 仍保留从 `dcu_comm_info` 读取物理单播 MAC 的既定行为。
  - `cmd/dcu/dcu_north_adapter.c` 保持 `<= 205` 行。

## 2. 合并树实测结果（`feat/dcu`）
- **Clean Release Build + Warnings**：`check_build_warnings.py` 0 warning。
- **目标回归**：`ctest -R 'dcu|dlt698'` 全绿。
- **守卫自检**：`run_guard_selftest.py`（含 `check_composition_root_budget.py`、`check_no_dynamic_memory.py`）全绿。
- **ASAN**：`test_dcu_698_file`、`test_dcu_698_comm`、`test_dcu_698_axdr`、`test_dcu_698_object_model`、`test_dcu_698_p4_matrix` 0 泄漏/越界。
- **结论**：`VERIFIED`。
