# DCU-D6-04a 五栏规格：Batch 7 对象的驱动帧级 DAR/ACL 矩阵

## 1. 业务规则（Business Rules）

- 在 `tests/test_dcu_698_p4_matrix.c` 新增用例，经真实 `dlt698_driver` + 真实 DCU 源
  （`dcu_698_appconn_object_list` 与 `dcu_north_resolve_axdr`）发 GET 帧，断言 DAR：
  - Class 2 `0x10100200`：ACL 放行 → 成功帧；无样本时载荷为 42 字节 `01 05` + 5 组空需量；
  - `0x10100300`（A3 定义未实现）：DAR 5；`0x10100900` 驱动层先被 ACL 拒为 DAR 3，
    未定义属性的 DAR 4 只能在 resolver 层断言（`dcu_north_resolve_axdr`）；
  - Class 5 `0x200D0200` 未采样：DAR 5，不得为零数组；注入 A 相后 Data 载荷 92 字节
    （完整帧另加帧头/APDU）；
  - `0x200D0900`：驱动层 DAR 3（A9 未广告），resolver 层 DAR 4。
- 同一用例断言 ACL 会话对 `0x200D` 的 A1..A6 广告、对 A7 不广告（主站 A7 先 DAR 3）。
- 期望 DAR 来自 `foundation/include/edge_slave_plane.h` 与 `driver_dlt698.c` 的映射表，不从实现输出反推。
- 不改生产代码；只新增测试。

## 2. 不变量（Invariants）

- 用例复用现有 `setup_model`/`teardown_model` 与驱动帧辅助函数，不复制会话/ACL 逻辑。
- 用例之间对象表状态隔离（采样数据在用例内注入并在 teardown 复位）。
- 既有 Class 13/18/19/20/21/22/23/25/26 用例保持通过。

## 3. 可观测输出（Observable Outputs）

- GET 响应帧中的 DAR 字节与成功载荷按上述值断言；ACL 对象列表中 `0x200D` 属性位为 A1..A6。
- 在 ASAN 下运行同用例无越界/泄漏。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings。
- `ctest -R 'test_dcu_698_p4_matrix'` 通过；ASAN 通过。
- 不改 `ci/mutation_guards.tsv`（测试单元）。

## 5. 非目标（Non-Goals）

- 不覆盖 0x1020..0x1043（`DCU-D5-01d` 负责）。
- 不新增线缆级字节向量（`DCU-D6-02c` 负责）。
