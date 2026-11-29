# DCU-D5-01c 五栏规格：Class 2 最大需量（0x1010..0x1013）对象表表驱动接线

## 1. 业务规则（Business Rules）

- 在 `cmd/dcu/dcu_698_demand.{h,c}` 新增表驱动 A-XDR 读取适配器：
  `int dcu_698_demand_read_axdr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap, size_t *len)`
  - 仅支持 `attr_id == 2`（最大需量及发生时间数组）。
  - `attr_id` 属于 Class 2 定义（`dcu_698_class_defines_attr(IC_MAX_DEMAND, attr_id)`，即 A1/A3）但未实现时返回 `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5）；未定义的属性号返回 `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）。
  - `attr_id == 2` 时调用 `dcu_698_demand_encode_attr(0, oad, buf, cap, len)`；若返回非 0（如缓冲区不足或无效 OAD），返回 `EDGE_SLAVE_SRC_TEMPORARY`（DAR 2）或 `EDGE_SLAVE_SRC_NOT_FOUND`（DAR 6）。
  - 槽位 0 是终端计量点约定（`scope` 无寻址能力）；本单只暴露槽位 0 的需量，多表寻址为非目标。
- 在 `cmd/dcu/dcu_698_object_model.c` 中：
  - 将 `0x1010..0x1013` 四行配置 `.read_axdr = dcu_698_demand_read_axdr` 与 `.attr_mask = {[BYTE(2)] = BIT(2)}`。
  - 在 `dcu_698_object_model_init` 与 `dcu_698_object_model_reset` 中调用 `dcu_698_demand_reset(-1)`；在 `_devmgr_demand_init`（4300 M6）中调用 `dcu_698_demand_reset(-1)`。
- **严禁**修改 `cmd/dcu/dcu_698_axdr.c`（已达 1487 行，逼近 1500 行 SRP 上限）。

## 2. 不变量（Invariants）

- 零动态内存分配（`check_no_dynamic_memory.py` 绿）。
- 协议 OI/OAD 常量仅存在于 `cmd/` 下（`check_protocol_id_isolation.py` 绿）。
- 对象表总行数（143）与 ACL 条目数（138）保持不变。
- 无样本或未满 15 分钟滑差窗口时，`dcu_698_demand_read_axdr` 编码 5 项 `{ double-long-unsigned(0), NULL(0x00) }`，不伪造发生时间。

## 3. 可观测输出（Observable Outputs）

- `dcu_north_resolve_axdr(ctx, 0x10100200, buf, cap, &len)` 返回 `0`，输出 `01 05`（array[5]）及 5 组 `02 02 06 <u32> <date_time_s | 00>`。
- `dcu_north_resolve_axdr(ctx, 0x10100300, ...)` 返回 `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5）；`0x10100900` 返回 `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）。
- 注入 15 分钟功率样本后，`0x10100200` 回读反映总需量及对应费率（单位 `0.0001 kW`）与真实 `date_time_s`。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- `tests/test_dcu_698_demand.c` 新增端到端 `dcu_north_resolve_axdr` 读写与 DAR 4/5 负例测试通过。
- ASAN 聚焦测试全绿。
- `ci/mutation_guards.tsv` 新增一条针对 `0x1010` `read_axdr` 接线的变异守卫（先证红、恢复后证绿）。

## 5. 非目标（Non-Goals）

- 不新增 `0x1020..0x1043` 到对象表/ACL（避免改变对象列表 143 / ACL 138 预算）。
- 不实现需量周期/滑差时间配置写（A3 保持只读 DAR 5）。
