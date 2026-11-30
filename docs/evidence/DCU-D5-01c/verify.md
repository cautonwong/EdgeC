# DCU-D5-01c 独立验证报告

## 1. 独立预期推导

- **标准与规格依据**：`docs/evidence/DCU-D5-01c/spec.md`、`foundation/include/edge_slave_plane.h`、`foundation/include/dlt698_codec.h`。
- **独立期望值（不看实现推导）**：
  - A-XDR 无样本：`01 05` + 5 × `02 02 06 00 00 00 00 00` → 长度 42 字节；时标为 NULL（`00`），不伪造。
  - 15 个连续分钟样本 1.2345 kW（费率 0）：总需量 1.2345 × 10000 = 12345 = `0x00003039`；15 分钟窗口在最后一个分钟完成，时标为真实 `date_time_s`（tag `0x1C` + 7 字节）。
  - 条目 0（总）与条目 1（费率 1）各 15 字节，费率 2..4 各 8 字节，总长 2 + 15 + 15 + 3×8 = 56 字节。
  - DAR：A2 → 0；A1/A3 类定义未实现 → `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5）；A4+ 未定义 → `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）；对象表无此 OI → `EDGE_SLAVE_SRC_NOT_FOUND`（DAR 6）。
- 规格中的 `EDGE_SLAVE_SRC_UNSUPPORTED` 不存在；DAR 5 由 `EDGE_SLAVE_SRC_CLASS_MISMATCH` 承载（`edge_slave_plane.h:67`，`driver_dlt698.c:245`），规格已修订。

## 2. 分支实测（`dcu/D5-01c-demand-wiring`，`677a6720`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`（唯一 warning 属 third-party open62541）。
- `ctest -R 'test_dcu_698_demand|test_dcu_698_axdr|test_dcu_698_catalog|test_dcu_698_p4_matrix|test_dcu_698_appconn|test_dcu_698_object_model'` → 6/6 通过（catalog 断言对象表 143 行、ACL 138 条不变）。
- ASAN：`test_dcu_698_demand` 12/12 通过，0 报错。
- 变异守卫 `DCU-D5-01c-demand-axdr-read-wiring`：变异后 rc=8（红），恢复后 rc=0（绿），哈希校验通过。
- `check_protocol_id_isolation.py`、`check_no_dynamic_memory.py` → rc=0。

## 3. 合并树实测（`feat/dcu`，`3089a526`）

- Clean Release 构建 0 告警；`ctest -R 'dcu|dlt698'` 56/56 通过。
- `run_guard_selftest.py` 全绿；`check_ci_gate_parity.py` 21 arch + 4 formal 对齐。
- 三条新变异守卫在合并树重跑 3/3 敏感；`check_formal.sh --strict --owner dcu`：18437 properties 通过。
- ASAN 三目标（demand/harmonic/node_pipeline）均通过。
- **结论**：`VERIFIED`。
