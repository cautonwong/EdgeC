# DCU-D6-04a 独立验证报告

## 1. 独立预期推导

- **依据**：`docs/evidence/DCU-D6-04a/spec.md`、`foundation/include/edge_slave_plane.h`（DAR 映射）、`cmd/dcu/dcu_698_appconn.c`（ACL 广告）。
- ACL 先于 resolver：未广告的属性（如 `0x10100900`、`0x200D0900`）驱动层回 DAR 3；DAR 4 只能在 resolver 层观察到。
- `0x10100200` 无样本数据 42 字节 `01 05` + 5 组空需量；`0x10100300` DAR 5。
- `0x200D` A1..A6 均广告 → GET 回 DAR 5（未采样/未实现）；A7 未广告 → DAR 3。
- 注入 A 相后 `0x200D0200` Data 92 字节，首项 `10 00 64`。

## 2. 分支实测（`dcu/D6-04a-batch8`，`797093a8`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`。
- `ctest -R test_dcu_698_p4_matrix` → 通过；ASAN 10/10 通过。
- 规格与实现冲突已按现实修正（`b8e8e4dc`）：驱动层 ACL 先拒，DAR 4 只经 resolver 断言；谐波 92 字节是 Data 载荷不是整帧。

## 3. 合并树实测（`feat/dcu`）

- Clean Release 0 告警；`ctest -R 'test_dcu_698_wire_vectors|test_dcu_698_p4_matrix'` 2/2 通过。
- **结论**：`VERIFIED`。
