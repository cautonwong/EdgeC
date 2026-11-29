# DCU-D3-07d 五栏规格：3011 停电事件记录可读（标准事件记录单元）

## 1. 业务规则（Business Rules）

- 在 `cmd/dcu/dcu_698_class_event.{h,c}` 新增：
  - `int dcu_698_event_append(dcu_event_obj_t *evt, uint32_t slot_id, uint64_t mono_ns, uint64_t epoch_s, bool recover);`
    - 发生（`recover == false`）：记录倒序前移（最新在 `records[0]`），`index` = 原最新 index + 1（空表为 1），
      写 `start_time={mono_ns, epoch_s}`、`is_active=true`、`last_start_time`；表满时丢弃最旧一条。
    - 恢复（`recover == true`）：找到该 slot 的 `is_active` 最新记录，写 `end_time={mono_ns, epoch_s}`、
      `is_active=false`、`last_end_time`；找不到活动记录则不追加、返回 -1（不伪造起点/终点）。
  - `int dcu_698_event_3011_encode_axdr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap, size_t *len);`
    - 仅 `obj->oi == 0x3011`；`attr_id == 2` 编码 `array` 标准事件记录单元（表 3301，3011 的
      `事件发生源∷=NULL`）：
      `structure{ double-long-unsigned index, date_time_s start, date_time_s end, NULL source, array(0) 上报状态 }`
      —— 结构项数 5，无关联对象数据；结束时间未定用表 49 非法时标（与 A6 现有编码一致），不写 0 或伪时间。
    - 空表编码 `01 00`；记录数上限 `MAX_EVENT_RECORDS`。
    - 非 A2：类定义（Class 7 A1..A10）但未实现 → `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5），
      未定义（A11+）→ `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）；空实例 → `EDGE_SLAVE_SRC_NOT_FOUND`。
- 在 `cmd/dcu/dcu_698_object_model.c` 的 3011 行挂 `.read_axdr = dcu_698_event_3011_encode_axdr`
  与 `.attr_mask = {[BYTE(2)] = BIT(2)}`；3013 不动。
- 在 `cmd/dcu/dcu_node.c`：
  - 新增 `dcu_event_obj_t evt_3011;` 与 `bool outage_active_prev;`；`dcu_node_create_in` 中
    `memset` + `oi = 0x3011` + `is_enabled = true`。
  - `_node_ingest_sample` 增加 `uint64_t mono_ns` 参数（生产 sink 传 `uv_hrtime()`，受控 feed 传
    `now_ns`）；相电压评估后比较 `FULL_BLACKOUT` 与 `outage_active_prev`：
    进入 → `dcu_698_event_append(&node->evt_3011, 0, mono_ns, epoch_s, false)`；
    离开 → `... , true)`；稳态不追加；仅在槽位 0 路径执行。
- **严禁**修改 `cmd/dcu/dcu_698_axdr.c`、`foundation/`、`modules/`；协议 ID 只在 `cmd/`。
- 3011 已在 Class 20 ACL 中（A1..A10 只读、0 方法），本单不改 ACL 与对象计数。

## 2. 不变量（Invariants）

- 3011 A2 的记录只来自真实 `FULL_BLACKOUT` 边沿；稳态重复电压样本不新增记录。
- 发生/恢复时间同时有单调时标与民用时标；任一侧缺失时该记录不可编码（返回失败），不写 0 或伪时间。
- 记录数不超过 `MAX_EVENT_RECORDS`；倒序排列，index 单调递增。
- 3011 之外的 OI 经该编码器返回 `EDGE_SLAVE_SRC_NOT_FOUND`；零动态内存。
- 对象表行数 155、ACL 150 不变。

## 3. 可观测输出（Observable Outputs）

- 初始 `dcu_north_resolve_axdr(ctx, 0x30110200, ...)` 返回 `0`，载荷 `01 00`（空表）。
- 三相全失压边沿后返回 `0`：`01 01` + `structure{05, dlu(1), date_time_s(发生), 非法时标, NULL, 数组(0)}`；
  恢复后同一条记录的结束时间变为真实 `date_time_s`；再次停电产生第 2 条（新的在 `records[0]`，index=2）。
- `0x30110300`、`0x30110900` 返回 DAR 5；`0x30110B00` 返回 DAR 4。
- 主站 GET 帧经驱动读取 3011 A2：ACL 放行，DAR 0，载荷同上。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- `tests/test_dcu_node_pipeline.c` 新增 3011 空表/边沿/恢复/二次停电/DAR 用例；测试全过且 ASAN 绿。
- 新增驱动帧级用例（或由 `DCU-D6-04b` 单独交付）覆盖 ACL 放行与 3011 A2 载荷。
- `ci/mutation_guards.tsv` 新增一条守卫：去掉进入停电时的 `dcu_698_event_append`，测试变红；恢复后变绿。
- `check_protocol_id_isolation.py`、`check_no_dynamic_memory.py` 绿。

## 5. 非目标（Non-Goals）

- 不实现 3011 A6 配置参数写、方法、上报状态位与关联对象快照（无端口/来源，保持 DAR 5）。
- 不实现 3013（电能表清零事件）与主动上报（ADR-0017）。
