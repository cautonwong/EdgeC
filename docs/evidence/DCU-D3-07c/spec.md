# DCU-D3-07c 五栏规格：采样落盘路径接入统计、需量与停上电桥接

## 1. 业务规则（Business Rules）

- **采样入口只有一个领域缝**：在 `cmd/dcu/dcu_node.c` 新增
  `static void _node_ingest_sample(dcu_node_t *node, uint32_t device_id, uint32_t tag_id, double val, uint64_t epoch_s)`，
  所有统计/需量/停上电副作用都在这里发生；调用方只提供样本，不重复分发。
- **生产落盘路径必须经过该缝**：poller 的 `sink_ops.record_telemetry` 是生产唯一写入点（`dcu_poller.c` 里只有这一处调用）。
  把 `poller_sink_ops_t.ctx` 从 `&node->storage` 改为 `node`，并新增
  `static int _node_record_telemetry(void *ctx, const char *addr, uint32_t device_id, uint32_t tag_id, double val)`：
  先 `dcu_storage_write_telemetry(&node->storage, ...)`，写成功再
  `_node_ingest_sample(node, device_id, tag_id, val, (uint64_t)time(NULL))`。
  同一 sink 的 `commit_batch` 共用 `ctx`，必须同步改为
  `static int _node_commit_batch(void *ctx)`，内部调用 `dcu_storage_flush(&((dcu_node_t *)ctx)->storage)`，
  否则批量提交会把 `dcu_node_t *` 当 `dcu_storage_t *` 用。
  **不改 `dcu_poller.c` 的回调线程模型与函数签名**。
- **测试/聚合入口复用同一缝**：`dcu_node_feed_meter_reading` 在原有持久化与 DataHub 发布之后调用
  `_node_ingest_sample`；原有返回值、持久化与发布语义不变。
- **民用时标边界规则**：样本时标是单调时钟（poller 传 `uv_hrtime()`），698 的 `date_time_s` 只接受民用时间。
  在入口统一换算：`epoch_s = ts_ns / 1000000000ULL`；`dcu_698_epoch_is_civil(epoch_s)` 不成立时改用 `(uint64_t)time(NULL)`。
  单调时标绝不进入 `dcu_698_stat_ingest` / `dcu_698_demand_ingest` / `dcu_698_outage_bridge_evaluate`。
- **_node_ingest_sample 的分发规则**（`device_id` 是槽位 `slot_id`）：
  - `dcu_698_stat_ingest(tag_id, val, epoch_s)`；**仅 `device_id == 0`**。
  - `tag_id == OAD_ACTIVE_POWER_TOTAL && device_id == 0` 时调用
    `dcu_698_demand_ingest(0, 0x1010u, val, 0, epoch_s)`。
  - 相电压来源用生产实际发出的内部 tag（`dcu_698_rules.c` 的 `oad` 列）：
    `OAD_VOLTAGE` → A 相、`TAG_VOLTAGE_B` → B 相、`TAG_VOLTAGE_C` → C 相；
    **仅 `device_id == 0`** 时更新 `node->last_ua/last_ub/last_uc` 并调用
    `dcu_698_outage_bridge_evaluate(&node->outage_bridge, &node->outage_detector, &node->soe_engine, last_ua, last_ub, last_uc, 220.0, 3300, epoch_s * 1000ULL)`。
  - 槽位 0 是终端计量点约定：对象表无按表寻址能力（`scope` 无读者），多表寻址列为非目标。
    其它槽位的样本不进入这三个引擎，避免把多块表混成一个统计值或一个停电状态。
- 在 `cmd/dcu/dcu_node.c` 的 `struct dcu_node_s` 增加 `dcu_outage_detector_t outage_detector;`、
  `dcu_soe_event_engine_t soe_engine;`、`dcu_698_outage_bridge_t outage_bridge;`、
  `double last_ua, last_ub, last_uc;`（初值 `220.0`）；在 `dcu_node_create_in` 中
  `dcu_outage_detector_init` / `dcu_soe_init` / `dcu_698_outage_bridge_init` 并置三相初值。
- 在 `cmd/dcu/dcu_node.h` 新增只读访问器
  `const dcu_soe_event_engine_t *dcu_node_get_soe_engine(const dcu_node_t *node);`
- 协议常量只用 `cmd/dcu/dcu_router.h` 已有的 `OAD_ACTIVE_POWER_TOTAL` / `OAD_VOLTAGE` /
  `TAG_VOLTAGE_B` / `TAG_VOLTAGE_C`；不得在 `dcu_node.c` 写相电压裸 OAD，不得修改 `cmd/dcu/dcu_698_axdr.c`。

## 2. 不变量（Invariants）

- 零动态内存分配（`check_no_dynamic_memory.py` 绿）。
- `dcu_poller.c` 不改；生产样本只在 `_node_record_telemetry` 一处进入领域引擎。
- 单调时标不进入 698 编码器：stat/demand 的 `date_time_s` 只可能是民用时间或 NULL。
- 停上电 SOE 仅在 `FULL_BLACKOUT` 边沿跃迁时产生 `3011`/`3106`；稳态重复喂入同一相电压不新增记录。
- 非槽位 0 的样本不改变 stat 条目、demand 槽位 0 或停电状态。
- `dcu_node_feed_meter_reading` 返回值、持久化与 DataHub 发布语义不变。

## 3. 可观测输出（Observable Outputs）

- 直接调用 `dcu_node_get_poller(node)->sink_ops.record_telemetry`（生产路径，无样本时标参数）喂入电压与功率样本后：
  `dcu_698_stat_get_entries` 计数递增，三相全失压/恢复在 `dcu_node_get_soe_engine(node)` 产生 `3011`/`3106` 边沿记录，稳态重复不新增。
  该路径的时标来自 `time(NULL)`，因此不用于验证 15 分钟滑差窗口。
- `dcu_node_feed_meter_reading`（带受控民用时标）喂入 15 个连续分钟的 `OAD_ACTIVE_POWER_TOTAL` 后，
  `dcu_698_demand_get(0, 0x1010, 0, ...)` 读出有效最大需量，发生时标等于第 15 个样本的民用时标。
- 生产路径喂入非槽位 0 的电压 0.0 不产生 SOE，不改变槽位 0 的统计与需量。
- 两个入口共用 `_node_ingest_sample`：生产入口证明分发路由，受控入口证明滑差窗口与时标语义。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- 新增 `tests/test_dcu_node_pipeline.c`（并在 `tests/CMakeLists.txt` 注册），覆盖：
  生产 sink 路径的 stat 计数与三相全失压/恢复 SOE 边沿与去抖、`dcu_node_feed_meter_reading` 受控路径的
  demand 15 分钟滑差与民用发生时标、非槽位 0 隔离、单调时标回退民用时间后需量编码仍可读；测试全过且 ASAN 绿。
- `ci/mutation_guards.tsv` 新增一条针对 `_node_record_telemetry` 调用 `_node_ingest_sample` 的变异守卫
  （先证红、恢复后证绿）。
- `run_guard_selftest.py`、`check_protocol_id_isolation.py`、`check_no_dynamic_memory.py` 绿。

## 5. 非目标（Non-Goals）

- 不实现按表（多槽位）寻址的 698 对象读取；槽位 0 是终端计量点约定，其它槽位不在北向暴露。
- 不接入终端自身辅助电源的真实电压采样端口（通过样本注入端口驱动）。
- 不改 `dcu_poller.c` 异步回调线程模型。
- 不接入主站主动上报（ADR-0017 不在本单元范围内）。
