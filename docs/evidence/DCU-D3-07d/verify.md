# DCU-D3-07d 独立验证报告

## 1. 独立预期推导

- **依据**：`docs/evidence/DCU-D3-07d/spec.md`、`docs/698_parsed.md` 表 3301 与 3011 条目（`事件发生源∷=NULL`）、表 49 非法时标（`0x1C` + 7×`0xFF`）。
- 每条记录 = `structure(5)`：`double-long-unsigned` 序号、发生 `date_time_s`、结束 `date_time_s`（未结束编表 49 非法时标）、`NULL` 发生源、`array(0)` 上报状态；无关联对象数据。
- 单条记录字节数 = 2（structure 头）+ 5（dlu）+ 8（发生）+ 8（结束）+ 1（NULL）+ 2（空数组）= 26；表头 `01 <count>`。
- 空表 `01 00`；一次停电后 `01 01` + 序号 1；恢复后结束时间变为真实民用时标；第二次停电后 `01 02`，新记录在前（序号 2），旧记录保留结束时间。
- DAR：A3/A9（类定义未实现）→ 5；A11（未定义）→ 4；未绑定实例 → 6（生产由聚合根绑定）。

## 2. 分支实测（`dcu/D3-07d-batch11`，`2d74ada8`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`。
- `ctest -R 'test_dcu_node|test_dcu_node_pipeline|test_dcu_698_axdr|test_dcu_698_catalog|test_dcu_698_p4_matrix|test_dcu_698_object_model|test_dcu_698_appconn'` → 7/7 通过。
- ASAN：`test_dcu_node_pipeline` 5/5 通过，0 报错。
- 变异守卫 `DCU-D3-07d-3011-occurrence-append`：变异 rc=8（红），恢复 rc=0（绿）；签名变化后 `DCU-D3-07c-sink-ingest` 的 find 串同步更新并重证 2/2 敏感。
- `check_protocol_id_isolation.py`、`check_no_dynamic_memory.py`、`check_doc_references.py` → rc=0。

## 3. 合并树实测（`feat/dcu`，`65c90322`）

- Clean Release 0 告警；`ctest -R 'dcu|dlt698'` 56/56 通过；`run_guard_selftest.py` 全绿；两条守卫在合并树重跑敏感。
- **结论**：`VERIFIED`。

## 4. 残留风险

- 表满淘汰、恢复时无活动记录两条路径已实现但仅由代码审查覆盖，未单独构造用例；记录序号为 `uint16_t`，65535 次停电后回绕（既有结构上限）。
