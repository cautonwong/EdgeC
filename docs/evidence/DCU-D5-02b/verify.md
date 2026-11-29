# DCU-D5-02b 独立验证报告

## 1. 独立预期推导

- **标准与规格依据**：`docs/evidence/DCU-D5-02b/spec.md`、`foundation/include/dlt698_codec.h`（`DLT698_TAG_ARRAY=1`、`DLT698_TAG_LONG=16`）、`cmd/dcu/dcu_power_quality.h`。
- **独立期望值（不看实现推导）**：
  - 编码形状：`01 1E` + 30 × (`10` + 2 字节有符号大端) = 92 字节；第 k 次谐波含率 = `components[k] / fundamental × 100`，再 ×100 存入 0.01% 单位。
  - 用例 `components[k] = 0.22k`、`fundamental = 220`：含率 = 0.1k% → 编码值 = 10k（k=2..31）。
  - 用例 `components[2]=2.2`：含率 1.0% → 100；`components[3]=11.0`：5.0% → 500。
  - 溢出：`40000/220×100×100 ≈ 1.8e6` → 夹到 `INT16_MAX`（32767）；负值夹到 `INT16_MIN`（-32768）。
  - DAR：A2/A3/A4 未采样 → 5；A1/A5/A6 已定义未实现 → 5；A7+ 未定义 → 4；未伪造零数组。

## 2. 分支实测（`dcu/D5-02b-harmonic-wiring`，`a5b5eab7`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`。
- `ctest -R 'test_dcu_698_harmonic|test_dcu_698_axdr|test_dcu_698_catalog|test_dcu_698_p4_matrix'` → 4/4 通过（对象表 143 / ACL 138 不变）。
- ASAN：`test_dcu_698_harmonic` 5/5 通过，0 报错。
- 变异守卫 `DCU-D5-02b-harmonic-unsampled-dar5`：变异 rc=8（红），恢复 rc=0（绿），哈希校验通过。
- `check_protocol_id_isolation.py`、`check_no_dynamic_memory.py` → rc=0。
- 构建图变更：`dcu_power_quality.c` 加入 `dcu_app_lib` 以便复用 `dcu_analyze_harmonics_thd`；既有两个独立测试仍直接编译该文件，链接无重复符号，全量构建通过。

## 3. 合并树实测（`feat/dcu`，`3089a526`）

- Clean Release 构建 0 告警；`ctest -R 'dcu|dlt698'` 56/56 通过。
- `run_guard_selftest.py` 全绿；三条新变异守卫 3/3 敏感；ASAN 三目标通过。
- **结论**：`VERIFIED`。
