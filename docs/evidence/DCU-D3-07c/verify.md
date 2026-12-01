# DCU-D3-07c 独立验证报告

## 1. 独立预期推导

- **标准与规格依据**：`docs/evidence/DCU-D3-07c/spec.md`、`cmd/dcu/dcu_router.h`、`cmd/dcu/dcu_698_rules.c`、`cmd/dcu/dcu_698_stat.c`、`cmd/dcu/dcu_698_outage_bridge.h`。
- **独立期望值（不看实现推导）**：
  - 生产样本入口是 poller 的 `sink_ops.record_telemetry`（`dcu_poller.c` 唯一调用点）；`dcu_node_feed_meter_reading` 只被测试调用，不能单独作为接线落点。
  - 生产相电压 tag 是规则表内部 tag：`OAD_VOLTAGE`(A)、`TAG_VOLTAGE_B`(B)、`TAG_VOLTAGE_C`(C)；CSD 元素 OAD `0x20000201/.202` 不是 poller 发出的 tag。
  - 民用时标：`uv_hrtime()` 派生的秒数远小于 2000-01-01（`DCU_698_EPOCH_MIN`），`dcu_698_epoch_is_civil` 必为假；必须回退 `time(NULL)`，否则需量 `date_time_s` 编码失败。
  - 15 分钟窗口：15 个连续分钟、每样本 5.0 kW → 总需量 5.0 kW，发生时标 = 第 15 个样本的民用分钟。
  - SOE：三相电压依次 0 → 进入 `FULL_BLACKOUT` 边沿，记录 3011 + 3106 各一条 TRIGGERED；稳态重复不新增；三相恢复 220 各一条 RESTORED。
  - 非槽位 0 样本不改变统计、需量和 SOE；槽位 0 是终端计量点约定（对象表无寻址能力）。

## 2. 分支实测（`dcu/D3-07c-node-pipeline`，`dddb5721`）

- Clean Release 重建：`check_build_warnings.py` → `No new violations`。
- `ctest -R 'test_dcu_node|test_dcu_node_pipeline'` → 2/2 通过。
- ASAN：`test_dcu_node_pipeline` 4/4 通过，0 报错。
- 变异守卫 `DCU-D3-07c-sink-ingest`（删掉 sink 内的 ingest 调用）：变异 rc=8（红），恢复 rc=0（绿），哈希校验通过。
- `check_protocol_id_isolation.py`、`check_no_dynamic_memory.py` → rc=0。

## 3. 合并树实测（`feat/dcu`，`3089a526`）

- Clean Release 构建 0 告警；`ctest -R 'dcu|dlt698'` 56/56 通过。
- `run_guard_selftest.py` 全绿；三条新变异守卫 3/3 敏感；ASAN 三目标通过。
- 设计修订记录：初版规格把副作用放在测试专用入口，并映射到 poller 不发出的 OAD；已在本分支重写（`2ccca5ba`、`4778358c`、`7fea86af`），被丢弃的旧 WIP 备份在 `/tmp/dcu-batch7-abandoned/`。
- **结论**：`VERIFIED`。
