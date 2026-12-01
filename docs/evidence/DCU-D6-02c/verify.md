# DCU-D6-02c 独立验证报告

## 1. 独立预期推导

- **依据**：`docs/evidence/DCU-D6-02c/spec.md`、`foundation/include/dlt698_codec.h`、A-XDR 规则。
- 无样本：`01 05` + 5 × `02 02 06 00 00 00 00 00` = 42 字节。
- 15 分钟 1.2345 kW：12345 = `0x00003039`；总与费率 1 各 15 字节（`02 02 06 00003039` + `1C` 时标 7 字节），费率 2..4 各 8 字节 → 56 字节。时标 1700000040+14×60 = UTC 2023-11-14 22:28:00 → `1C 07 E7 0B 0E 16 1C 00`。
- 谐波：`components[2]=2.2/220 → 1.0% → 100 = 0x0064`；载荷 `01 1E` + 30×3 = 92 字节。
- 未采样谐波必须是 DAR 5 且 `len` 保持 0，不能返回零数组。

## 2. 分支实测（`dcu/D6-02c-batch8`，`478179e7`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`。
- `ctest -R test_dcu_698_wire_vectors` → 通过；ASAN 21/21 通过。
- 负向自检：把期望字节 `0x64` 改成 `0x65`，`test_wire_harmonic_sampled_axdr` 失败；恢复后通过。
- 设计选择：`date_time_s` 经 `localtime_r` 编码，测试在 `main()` 固定 `TZ=UTC` 使 56 字节向量与主机时区无关（仅该测试进程）。

## 3. 合并树实测（`feat/dcu`）

- Clean Release 0 告警；`ctest -R 'test_dcu_698_wire_vectors|test_dcu_698_p4_matrix'` 2/2 通过。
- **结论**：`VERIFIED`。
