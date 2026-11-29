# DCU-D3-07c 五栏规格：采样落盘路径接入统计、需量与停上电桥接

## 1. 业务规则（Business Rules）

- 在 `cmd/dcu/dcu_node.c` 的 `struct dcu_node_s` 中增加：
  - `dcu_outage_detector_t outage_detector;`
  - `dcu_soe_event_engine_t soe_engine;`
  - `dcu_698_outage_bridge_t outage_bridge;`
  - `double last_ua, last_ub, last_uc;`（初值 `220.0`，随相电压或总电压样本更新）。
- 在 `dcu_node_create_in` 中初始化 `dcu_outage_detector_init`、`dcu_soe_event_engine_init`、`dcu_698_outage_bridge_init` 及默认三相电压 `220.0`。
- 在 `dcu_node_feed_meter_reading(node, meter_addr, oad, val, ts_ns)` 采样落盘路径：
  - 将 `ts_s = now_ns / 1000000000ULL`（若为 0 则回退 `(uint64_t)time(NULL)`，确保非零民用时间戳用于滑差窗口）。
  - 调用 `dcu_698_stat_ingest(oad, val, ts_s)`。
  - 若 `oad == OAD_ACTIVE_POWER_TOTAL` 且 `dev_id < DCU_DEMAND_MAX_METERS`，调用 `dcu_698_demand_ingest((int)dev_id, 0x1010u, val, 0, ts_s)`。
  - 若 `oad == OAD_VOLTAGE`（或相电压 OAD `0x20000201`/`0x20000202`/`0x20000203`）：更新对应相电压（总电压 `OAD_VOLTAGE` 同步更新 `last_ua/last_ub/last_uc`），并调用 `dcu_698_outage_bridge_evaluate(&node->outage_bridge, &node->outage_detector, &node->soe_engine, node->last_ua, node->last_ub, node->last_uc, 220.0, 3300, now_ns / 1000000ULL)`。
- 在 `cmd/dcu/dcu_node.h` 新增只读访问器：
  `const dcu_soe_event_engine_t *dcu_node_get_soe_engine(const dcu_node_t *node);`
- **严禁**修改 `cmd/dcu/dcu_698_axdr.c`；`dcu_node.c` 保持简洁（当前 701 行，远低于 1500 行上限）。

## 2. 不变量（Invariants）

- 零动态内存分配（`check_no_dynamic_memory.py` 绿）。
- 协议 OI/OAD 常量仅存在于 `cmd/` 下（`check_protocol_id_isolation.py` 绿）。
- 停上电 SOE 仅在 `FULL_BLACKOUT` 边沿跃迁时产生 `3011`/`3106` 记录，稳态重复喂入电压不重复记录。
- `dcu_node_feed_meter_reading` 原有返回值、持久化与 DataHub 发布语义保持不变。

## 3. 可观测输出（Observable Outputs）

- 连续向 `dcu_node_feed_meter_reading` 喂入 15 个连续分钟的 `OAD_ACTIVE_POWER_TOTAL` 样本后，`dcu_698_demand_get(dev_id, 0x1010, 0, ...)` 可读出有效最大需量与发生时标。
- 若 `dcu_698_stat` 已配置对应 `src_oad`，喂入样本后 `dcu_698_stat_get_entries` 计数递增。
- 喂入 `OAD_VOLTAGE = 0.0` 触发全失压后，`dcu_node_get_soe_engine(node)` 记录到 `3011` 与 `3106` 触发事件；恢复 `220.0` 后记录到恢复事件；稳态重复 `0.0` 或 `220.0` 不新增记录。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- 新增 `tests/test_dcu_node_pipeline.c`（并在 `tests/CMakeLists.txt` 注册），验证 demand + stat + outage SOE 端到端闭环，测试全过且 ASAN 绿。
- `ci/mutation_guards.tsv` 新增一条针对 `dcu_node_feed_meter_reading` 桥接调用的变异守卫（先证红、恢复后证绿）。

## 5. 非目标（Non-Goals）

- 不改 `dcu_poller.c` 异步回调线程模型（保留在 `dcu_node` 聚合根路径）。
- 不接入主站主动上报（ADR-0017 不在本单元范围内）。
