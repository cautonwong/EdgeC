# DCU-D6-04b 五栏规格：3011 事件记录的驱动帧级矩阵

## 1. 业务规则（Business Rules）

- 在 `tests/test_dcu_698_p4_matrix.c` 新增用例，经真实 `dlt698_driver` + 真实 DCU 源发 GET 帧读 3011：
  - 初始 `0x30110200`：ACL 放行（3011 已广告 A1..A10）→ 成功帧，Data 为 `01 00`；
  - 经 `dcu_698_event_append` 注入一次发生记录（slot 0、民用时标 T0）后：成功帧 Data 为
    `01 01` + `structure{05, dlu(1), date_time_s(T0), 非法时标, NULL, array(0)}`；
  - 注入恢复记录后：同一记录的结束时间变为真实 `date_time_s`；
  - `0x30110300` 与 `0x30110900`：DAR 5；`0x30110B00`：驱动层 DAR 3（未广告），resolver 层 DAR 4。
- 期望 DAR 来自 `foundation/include/edge_slave_plane.h` 与 `driver_dlt698.c` 映射；载荷期望来自
  `docs/698_parsed.md` 表 3301 与 3011 条目，不从实现输出反推。
- 不改生产代码；只新增测试。

## 2. 不变量（Invariants）

- 复用文件现有 `setup_model`/`teardown_model`、`_exchange`、`_get_dar` 与对象列表辅助，不复制会话/ACL 逻辑。
- 用例之间事件表状态隔离（teardown 复位对象模型；事件表由实例重置）。
- 既有 Class 13/18/19/20/21/22/23/25/26 与 Batch 7 用例保持通过。

## 3. 可观测输出（Observable Outputs）

- GET 响应帧的 DAR 与 Data 字节按上述值断言；3011 记录字段顺序与表 3301 一致。
- ASAN 下同用例无越界/泄漏。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings。
- `ctest -R 'test_dcu_698_p4_matrix'` 通过；ASAN 通过。
- 不改 `ci/mutation_guards.tsv`（测试单元）。

## 5. 非目标（Non-Goals）

- 不覆盖 3011 A6 配置或方法（未实现，保持 DAR 5）。
- 不新增线缆级向量（`DCU-D6-02d` 如需要另立）。
