# DCU-D5-01d 五栏规格：Class 2 其余最大需量 OI（0x1020..0x1043）诚实骨架

## 1. 业务规则（Business Rules）

- 在 `cmd/dcu/dcu_698_object_model.c` 的 `g_objects` 中，为 Class 2 其余 12 个 OI 新增对象行：
  `0x1020..0x1023`、`0x1030..0x1033`、`0x1040..0x1043`（反向有功 / 组合无功 1 / 组合无功 2 的最大需量）。
  - `class_id = IC_MAX_DEMAND`，`scope = DCU_OBJ_PER_METER`，**空属性掩码、空方法掩码、不挂 `read_axdr`**。
  - 产品没有反向有功/无功需量数据源，按诚实拒绝处理：GET 已定义属性回 DAR 5，未定义属性回 DAR 4；
    绝不返回全零需量数组（零数组会被主站当成“最大需量为 0”）。
- 在 `cmd/dcu/dcu_698_appconn.c` 的对象列表 ACL 中新增这 12 个 OI：
  - 属性 A1..A3 只读（复用 `k_attrs_demand`），方法 1/2 广告（复用 `k_methods_reset_exec`），
    使主站 ACTION 越过 ACL 到对象表后如实回 DAR 5。
- 不修改 `0x1010..0x1013` 已接线的行为，不修改 `dcu_698_demand.c`，不修改 `cmd/dcu/dcu_698_axdr.c`。
- 协议 ID 只允许出现在 `cmd/` 下。

## 2. 不变量（Invariants）

- 对象表行数 143 → 155，ACL 对象数 138 → 150（ACL 上限 224 内）；`tests/test_dcu_698_catalog.c`
  的计数断言与对象列表长度断言同步更新。
- 12 个新 OI 的 GET A1/A2/A3 全部回 `EDGE_SLAVE_SRC_CLASS_MISMATCH`（DAR 5）；A4 及以上回
  `EDGE_SLAVE_SRC_UNDEFINED`（DAR 4）；ACTION 方法 1/2 回 DAR 5；SET 回 DAR 3。
- 零动态内存；不新增数据源、不伪造数值。
- `0x1010..0x1013` 的 A2 仍由 `dcu_698_demand_read_axdr` 提供，行为不变。

## 3. 可观测输出（Observable Outputs）

- `dcu_north_resolve_axdr(ctx, 0x10200200, ...)` 与 `0x10300200`、`0x10400200` 返回
  `EDGE_SLAVE_SRC_CLASS_MISMATCH`；对应 A4 返回 `EDGE_SLAVE_SRC_UNDEFINED`；不再返回 DAR 6。
- `dcu_698_appconn_object_list` 输出包含 12 个新 OI，且每个 OI 广告属性 1..3、方法 1/2。
- 主站 ACL 会话对 `0x10200200` 不再回 DAR 3（ACL 放行后由 resolver 回 DAR 5）。

## 4. 验收判据（Acceptance Criteria）

- Clean Release 编译 0 warnings（`check_build_warnings.py`）。
- `tests/test_dcu_698_catalog.c`、`tests/test_dcu_698_appconn.c`、`tests/test_dcu_698_p4_matrix.c`
  更新后的断言全过；新增测试覆盖 12 个 OI 的 DAR 5/4 与 ACL 广告。
- ASAN 聚焦测试全绿。
- `ci/mutation_guards.tsv` 新增一条变异守卫：删掉一个新对象行 → 对应测试变红；恢复后变绿。

## 5. 非目标（Non-Goals）

- 不接反向有功/组合无功需量数据源，不实现方法 1/2 的复位语义。
- 不改变 `0x1010..0x1013` 的槽位 0 约定。
