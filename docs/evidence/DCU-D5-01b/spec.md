# DCU-D5-01b 五栏规格：Class 2 最大需量 (`1010..1013`) 滑差计算领域引擎

## 1. 业务规则
1. 新建 `cmd/dcu/dcu_698_demand.h` 与 `cmd/dcu/dcu_698_demand.c`，实现纯软件 15 分钟滑差最大需量领域引擎（覆盖正向/反向有功、组合无功 1/2：`0x1010`/`0x1020`/`0x1030`/`0x1040` 及分相）：
   - 固定静态滑差环形窗口（15 × 1 分钟子周期，无动态内存）与总及 4 费率最大需量及发生时标记录。
   - 提供 `dcu_698_demand_ingest(meter_slot, oad_class, power_kw, tariff_idx, ts_s)`、月/周期复位 `dcu_698_demand_reset` 及 A-XDR 编码器 `dcu_698_demand_encode_attr`。

## 2. 不变量
- 零动态内存（`check_no_dynamic_memory.py`）；未注入样本时最大需量为 0 且不伪造发生时间。

## 3. 可观测输出
- 连续注入 15 分钟功率样本后，滑差平均值正确更新对应总及费率最大需量与发生时标；复位后清零。

## 4. 验收判据
- `tests/test_dcu_698_demand.c` 全绿、`ctest -R 'dcu_698_demand'` 全绿、0 warning、ASAN 绿、`check_no_dynamic_memory.py` 通过。

## 5. 非目标
- 不在本单修改 `cmd/dcu/dcu_698_object_model.c`。
